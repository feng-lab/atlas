#include "zrpctraceservice.h"

#include "z3dmainwindow.h"
#include "z3drenderingengine.h"
#include "zdoc.h"
#include "zimgdoc.h"
#include "zseedtrace.h"
#include "zimgpackvoxelvolume.h"
#include "zmainwindow.h"
#include "zqobjectthreadinvoker.h"
#include "zrpcuidispatcher.h"
#include "zswcdoc.h"
#include "ztraceprobe.h"
#include "ztraceinspection.h"
#include "z3dtraceview.h"
#include <QBuffer>
#include <QImage>
#include <QPainter>
#include <QUuid>
#include <cmath>
#include <unordered_map>

namespace nim {

namespace {

namespace rpc = atlas::rpc;
using grpc::Status;
using grpc::StatusCode;
using Method = ZSwcPack::ExtensionMethod;

std::string uniqueId()
{
  return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
}

struct Proposal
{
  std::string id;
  rpc::TraceSource source;
  std::weak_ptr<const ZImgPack::VoxelSource> image;
  size_t anchor;
  Method method;
  std::vector<SwcNode> chain;
};

// A document can reuse object IDs. Scope revision tokens and the single
// outstanding proposal to the actual tree, including edits made by the GUI.
class TraceSession final : public QObject
{
  Q_OBJECT

public:
  explicit TraceSession(ZSwcPack& pack)
    : QObject(&pack)
  {
    connect(&pack, &ZSwcPack::swcChanged, this, [this] {
      pending.reset();
    });
  }

  static TraceSession& get(ZSwcPack& pack)
  {
    auto* session = pack.findChild<TraceSession*>(Qt::FindDirectChildrenOnly);
    return session ? *session : *new TraceSession(pack);
  }

  std::string revision(const ZSwcPack& pack) const
  {
    return id + "/" + std::to_string(pack.nodeRevision());
  }

  const std::string id = uniqueId();
  std::optional<rpc::TraceSource> source;
  std::weak_ptr<const ZImgPack> image;
  std::optional<Proposal> pending;
};

// All queued callbacks own their inputs and result, even if the caller
// cancels while a UI invocation is already running.
template<typename Result, typename Function>
Status onUi(ZRpcUiDispatcher* dispatcher, grpc::ServerContext* context, Result* output, Function work)
{
  CHECK(context);
  CHECK(output);
  if (!dispatcher) {
    return {StatusCode::FAILED_PRECONDITION, "Scene dispatcher unavailable"};
  }
  auto result = invokeOnObjectThreadWait(
    dispatcher,
    [dispatcher, work = std::move(work)]() mutable {
      std::pair<Status, Result> reply;
      auto* window = dispatcher->mainWindowUi();
      if (!window || !window->doc()) {
        reply.first = Status(StatusCode::FAILED_PRECONDITION, "No live document");
      } else {
        reply.first = work(*window, reply.second);
      }
      return reply;
    },
    "trace",
    [context] {
      return context->IsCancelled();
    });
  if (!result.ok) {
    return {context->IsCancelled() ? StatusCode::CANCELLED : StatusCode::UNAVAILABLE, result.error};
  }
  *output = std::move(result.value.second);
  return result.value.first;
}

Status sourceImage(ZDoc& doc, const rpc::TraceSource& source, std::shared_ptr<const ZImgPack>& image)
{
  auto& images = doc.imgDoc();
  if (!images.hasObjWithID(source.image_id())) {
    return {StatusCode::NOT_FOUND, "Unknown image"};
  }
  image = images.imgPackShared(source.image_id());
  const auto info = image->imgInfo();
  if (source.channel() >= info.numChannels || source.time() >= info.numTimes) {
    return {StatusCode::INVALID_ARGUMENT, "Channel or time outside image"};
  }
  const bool supported =
    (info.voxelFormat == VoxelFormat::Unsigned && (info.bytesPerVoxel == 1 || info.bytesPerVoxel == 2)) ||
    (info.voxelFormat == VoxelFormat::Float && (info.bytesPerVoxel == 4 || info.bytesPerVoxel == 8));
  if (std::max({info.width, info.height, info.depth}) > std::numeric_limits<int>::max()) {
    return {StatusCode::FAILED_PRECONDITION, "Volume exceeds the tracer's integer coordinate range"};
  }
  if (image->isNeuroglancerPrecomputed() || !supported || (!image->isDiskCached() && image->img().isEmpty())) {
    return {StatusCode::FAILED_PRECONDITION,
            "Tracing requires a locally readable unsigned 8/16 or floating-point volume"};
  }
  return Status::OK;
}

glm::dvec3 xyz(const rpc::Vec3& p)
{
  return {p.x(), p.y(), p.z()};
}

void writeXYZ(rpc::Vec3& dest, const glm::dvec3& point)
{
  dest.set_x(point.x);
  dest.set_y(point.y);
  dest.set_z(point.z);
}

bool validPoint(const ZImgInfo& info, const glm::dvec3& p, double radius)
{
  // Base-image coordinates refer to voxel centers. Keep subvoxel points
  // within the outer faces and ensure rounding always yields a valid voxel.
  const glm::dvec3 dims(info.width, info.height, info.depth);
  return glm::all(glm::greaterThan(p, glm::dvec3(-0.5))) && glm::all(glm::lessThan(p, dims - 0.5)) &&
         std::isfinite(radius) && radius > 0 &&
         std::max(dims.x, dims.y) + 2 * radius + 3 <= std::numeric_limits<int>::max();
}

void writePoint(rpc::TracePoint& dest, const SwcNode& n)
{
  writeXYZ(*dest.mutable_position(), {n.x, n.y, n.z});
  dest.set_radius(n.radius);
  dest.set_type(n.type);
}

void writeState(rpc::TraceState& state, ZSwcPack& tree, uint64_t id)
{
  state.mutable_version()->set_tree_id(id);
  state.mutable_version()->set_revision(TraceSession::get(tree).revision(tree));
  const auto& nodes = tree.decomposedNodes();
  state.set_node_count(nodes.size());
  state.set_can_undo(tree.undoStack()->canUndo());
  state.set_can_redo(tree.undoStack()->canRedo());
  if (tree.selectedNodes().size() == 1) {
    const auto it = std::find(nodes.begin(), nodes.end(), *tree.selectedNodes().begin());
    CHECK(it != nodes.end());
    state.set_selected_index(std::distance(nodes.begin(), it));
  }
}

template<typename F>
Status editTree(ZDoc& doc, const rpc::TraceVersion& version, F edit)
{
  auto& trees = doc.swcDoc();
  if (!trees.hasObjWithID(version.tree_id())) {
    return {StatusCode::NOT_FOUND, "Unknown SWC"};
  }
  auto& tree = trees.swcPack(version.tree_id());
  auto& session = TraceSession::get(tree);
  if (version.revision() != session.revision(tree)) {
    return {StatusCode::ABORTED, "Stale SWC revision. Read the tree again"};
  }
  if (tree.isLocked()) {
    return {StatusCode::FAILED_PRECONDITION, "SWC is locked"};
  }
  return edit(tree, session);
}

template<typename F>
Status useProposal(ZDoc& doc, const rpc::TraceVersion& version, const std::string& id, F action)
{
  return editTree(doc, version, [&](ZSwcPack& tree, TraceSession& session) -> Status {
    if (!session.pending || session.pending->id != id) {
      return {StatusCode::ABORTED, "Unknown or superseded branch proposal"};
    }
    auto& images = doc.imgDoc();
    const auto imageId = session.pending->source.image_id();
    if (!images.hasObjWithID(imageId) ||
        images.imgPackShared(imageId)->acquireVoxelRead() != session.pending->image.lock()) {
      return {StatusCode::ABORTED, "Source image changed"};
    }
    return action(tree, *session.pending);
  });
}

// Keep one projection per image view. Aliases can share the pack but have
// different transforms. A normal screenshot or camera edit leaves this intact.
class TraceCaptureState final : public QObject
{
  Q_OBJECT

public:
  explicit TraceCaptureState(ZImgPack& pack, size_t id)
    : QObject(&pack)
  {
    setObjectName(QString::number(id));
  }

  static TraceCaptureState* find(const ZImgPack& image, size_t id)
  {
    return image.findChild<TraceCaptureState*>(QString::number(id), Qt::FindDirectChildrenOnly);
  }

  std::string frameId;
  size_t channel = 0;
  std::weak_ptr<const ZImgPack::VoxelSource> source;
  std::shared_ptr<const Z3DTraceView> view;
};

struct VoxelRead
{
  std::shared_ptr<const ZImgPack::VoxelSource> read;
  std::unique_ptr<ZImgPackVoxelVolume> volume;
  std::optional<std::pair<glm::dvec3, glm::dvec3>> segment;
};

Status prepareRead(ZDoc& doc, const rpc::TraceSource& source, VoxelRead& out)
{
  std::shared_ptr<const ZImgPack> image;
  auto valid = sourceImage(doc, source, image);
  if (valid.ok()) {
    out.read = image->acquireVoxelRead();
    out.volume = std::make_unique<ZImgPackVoxelVolume>(image, source.channel(), source.time());
  }
  return valid;
}

Status probe(const VoxelRead& job, double threshold, rpc::TracePeaks& reply)
{
  if (!job.segment) {
    return Status::OK; // Pixel outside the clipped volume.
  }
  const auto& [start, end] = *job.segment;
  try {
    writeXYZ(*reply.mutable_start(), start);
    writeXYZ(*reply.mutable_end(), end);
    for (const auto& peak : traceProbePeaks(*job.volume, start, end, threshold)) {
      auto* out = reply.add_peaks();
      writeXYZ(*out->mutable_position(), peak.position);
      writeXYZ(*out->mutable_voxel(), glm::dvec3(peak.voxel));
      out->set_intensity(peak.intensity);
      out->set_fraction(peak.fraction);
    }
  }
  catch (const ZException& e) {
    return {StatusCode::INVALID_ARGUMENT, e.what()};
  }
  return Status::OK;
}

bool indexTriple(const rpc::Vec3& v)
{
  const auto p = xyz(v);
  return glm::all(glm::greaterThanEqual(p, glm::dvec3(0))) &&
         glm::all(glm::lessThanEqual(p, glm::dvec3(std::numeric_limits<int>::max()))) && p == glm::floor(p);
}

// A preview outside the requested slab must not look attached to an
// in-slab fiber. Clip each edge in 3D before projecting its centerline.
void drawBranch(QImage& image,
                const std::vector<glm::dvec3>& path,
                glm::dvec3 origin,
                int u,
                int v,
                double center,
                double halfThickness)
{
  const int depth = 3 - u - v;
  QPainter painter;
  const auto project = [&](glm::dvec3 p) {
    return QPointF(p[u] - origin[u] + .5, p[v] - origin[v] + .5);
  };
  for (size_t i = 1; i < path.size(); ++i) {
    auto a = path[i - 1];
    auto b = path[i];
    if (a[depth] > b[depth]) {
      std::swap(a, b);
    }
    const double lo = center - halfThickness;
    const double hi = center + halfThickness;
    if (a[depth] >= hi || b[depth] < lo) {
      continue;
    }
    const auto delta = b - a;
    if (a[depth] < lo) {
      a += delta * ((lo - a[depth]) / delta[depth]);
    }
    if (b[depth] > hi) {
      b += delta * ((hi - b[depth]) / delta[depth]);
    }
    if (!painter.isActive()) {
      // Preserve the raw grayscale projection when the entire path is outside the slab.
      image = image.convertToFormat(QImage::Format_RGB32);
      CHECK(painter.begin(&image));
      painter.setRenderHint(QPainter::Antialiasing);
      painter.setPen(QPen(QColor(255, 80, 12), 1., Qt::SolidLine, Qt::RoundCap));
    }
    painter.drawLine(project(a), project(b));
  }
}

bool encodePlane(const std::vector<uint8_t>& pixels,
                 const ZTraceInspection& views,
                 int u,
                 int v,
                 const rpc::TraceInspectRequest& req,
                 const std::vector<glm::dvec3>& path,
                 std::string& bytes)
{
  const int width = views.size[u], height = views.size[v];
  CHECK_EQ(pixels.size(), size_t(width) * height);
  QImage image(pixels.data(), width, height, width, QImage::Format_Grayscale8);
  if (!path.empty()) {
    const int depth = 3 - u - v;
    drawBranch(image,
               path,
               glm::dvec3(views.origin),
               u,
               v,
               xyz(req.center())[depth],
               xyz(req.slab_radius())[depth] + .5);
  }
  QBuffer buffer;
  if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) {
    return false;
  }
  bytes.assign(buffer.data().constData(), buffer.size());
  return true;
}

} // namespace

Status ZRpcTraceService::TraceCapture(grpc::ServerContext* context,
                                      const rpc::TraceCaptureRequest* req,
                                      rpc::TraceFrame* reply)
{
  CHECK(req);
  if (!req->width() || !req->height() || std::max(req->width(), req->height()) > std::numeric_limits<int>::max()) {
    return {StatusCode::INVALID_ARGUMENT, "Expected positive screenshot dimensions in the renderer's integer range"};
  }
  // Atlas's 3D volume displays the first time point. A different time point
  // can still be probed or inspected directly in source coordinates.
  if (req->source().time() != 0) {
    return {StatusCode::INVALID_ARGUMENT, "The 3D view displays time zero"};
  }
  auto* dispatcher = uiDispatcher();
  return onUi(dispatcher, context, reply, [r = *req, dispatcher](ZMainWindow& w, rpc::TraceFrame& out) -> Status {
    std::shared_ptr<const ZImgPack> image;
    auto valid = sourceImage(*w.doc(), r.source(), image);
    if (!valid.ok()) {
      return valid;
    }
    const size_t id = r.source().image_id();
    ZRpcUiDispatcher::Screenshot3DRequest shot;
    shot.width = static_cast<int>(r.width());
    shot.height = static_cast<int>(r.height());
    shot.path = QString::fromStdString(r.path());
    shot.overwrite = r.overwrite();
    shot.traceImageId = id;
    shot.traceChannel = r.source().channel();
    auto result = dispatcher->takeScreenshot3D(shot);
    if (!result.ok) {
      return {StatusCode::FAILED_PRECONDITION, result.error};
    }
    CHECK(result.traceView);
    auto* saved = TraceCaptureState::find(*image, id);
    if (!saved) {
      saved = new TraceCaptureState(*w.doc()->imgDoc().imgPackShared(id), id);
    }
    saved->frameId = uniqueId();
    saved->channel = shot.traceChannel;
    saved->view = std::move(result.traceView);
    saved->source = image->acquireVoxelRead();
    *out.mutable_source() = r.source();
    out.set_frame_id(saved->frameId);
    out.set_width(r.width());
    out.set_height(r.height());
    out.set_path(result.path.toStdString());
    return Status::OK;
  });
}

Status
ZRpcTraceService::TracePick(grpc::ServerContext* context, const rpc::TracePickRequest* req, rpc::TracePeaks* reply)
{
  CHECK(req);
  CHECK(reply);
  if (req->frame_id().empty() || !std::isfinite(req->threshold())) {
    return {StatusCode::INVALID_ARGUMENT, "Expected a tracing frame and finite threshold"};
  }
  VoxelRead job;
  auto status = onUi(uiDispatcher(), context, &job, [r = *req](ZMainWindow& w, VoxelRead& out) -> Status {
    auto valid = prepareRead(*w.doc(), r.source(), out);
    if (!valid.ok()) {
      return valid;
    }
    const size_t id = r.source().image_id();
    const auto* saved = TraceCaptureState::find(*w.doc()->imgDoc().imgPackShared(id), id);
    if (!saved || saved->frameId != r.frame_id() || saved->source.lock() != out.read ||
        saved->channel != r.source().channel() || r.source().time() != 0) {
      return {StatusCode::ABORTED, "Tracing frame was superseded or belongs to another source"};
    }
    const glm::uvec2 pixel(r.x(), r.y());
    if (glm::any(glm::greaterThanEqual(pixel, saved->view->outputSize))) {
      return {StatusCode::OUT_OF_RANGE, "Pixel outside the captured image"};
    }
    out.segment = tracePixelSegment(*saved->view, pixel);
    return Status::OK;
  });
  return status.ok() ? probe(job, req->threshold(), *reply) : status;
}

Status ZRpcTraceService::TraceInspect(grpc::ServerContext* context,
                                      const rpc::TraceInspectRequest* req,
                                      rpc::TraceInspection* reply)
{
  CHECK(req);
  CHECK(reply);
  if (!req->has_center() || !req->has_radius() || !indexTriple(req->center()) || !indexTriple(req->radius()) ||
      !indexTriple(req->slab_radius())) {
    return {StatusCode::INVALID_ARGUMENT, "Expected nonnegative integer voxel indices and radii"};
  }
  const bool hasProposal = !req->proposal_id().empty();
  if (req->has_preview_version() != hasProposal) {
    return {StatusCode::INVALID_ARGUMENT, "A branch overlay requires both a tree revision and a proposal ID"};
  }
  struct Inspection : VoxelRead
  {
    std::vector<glm::dvec3> path;
  };
  Inspection job;
  auto status = onUi(uiDispatcher(), context, &job, [r = *req](ZMainWindow& w, Inspection& out) {
    auto valid = prepareRead(*w.doc(), r.source(), out);
    if (!valid.ok() || !r.has_preview_version()) {
      return valid;
    }
    return useProposal(*w.doc(),
                       r.preview_version(),
                       r.proposal_id(),
                       [&](ZSwcPack& tree, const Proposal& proposal) -> Status {
                         if (r.source().image_id() != proposal.source.image_id() ||
                             r.source().channel() != proposal.source.channel() ||
                             r.source().time() != proposal.source.time()) {
                           return {StatusCode::FAILED_PRECONDITION, "Overlay and inspection sources differ"};
                         }
                         const auto& parent = *tree.decomposedNodes()[proposal.anchor];
                         out.path.emplace_back(parent.x, parent.y, parent.z);
                         for (const auto& point : proposal.chain) {
                           out.path.emplace_back(point.x, point.y, point.z);
                         }
                         return Status::OK;
                       });
  });
  if (!status.ok()) {
    return status;
  }
  std::optional<glm::dvec2> window;
  if (req->has_window()) {
    window.emplace(req->window().low(), req->window().high());
  }
  try {
    const auto& volume = *job.volume;
    const auto views = traceInspection(volume,
                                       glm::ivec3(xyz(req->center())),
                                       glm::ivec3(xyz(req->radius())),
                                       glm::ivec3(xyz(req->slab_radius())),
                                       window,
                                       [context] {
                                         return context->IsCancelled();
                                       });
    *reply->mutable_source() = req->source();
    *reply->mutable_center() = req->center();
    *reply->mutable_slab_radius() = req->slab_radius();
    writeXYZ(*reply->mutable_origin(), glm::dvec3(views.origin));
    writeXYZ(*reply->mutable_size(), glm::dvec3(views.size));
    writeXYZ(*reply->mutable_spacing(), {volume.voxelSizeX(), volume.voxelSizeY(), volume.voxelSizeZ()});
    reply->mutable_window()->set_low(views.window.x);
    reply->mutable_window()->set_high(views.window.y);
    if (!encodePlane(views.xy, views, 0, 1, *req, job.path, *reply->mutable_xy_png()) ||
        !encodePlane(views.xz, views, 0, 2, *req, job.path, *reply->mutable_xz_png()) ||
        !encodePlane(views.yz, views, 1, 2, *req, job.path, *reply->mutable_yz_png())) {
      return {StatusCode::INTERNAL, "Could not encode inspection planes"};
    }
    // Include PNG overhead, color overlays and protobuf framing in the
    // default gRPC receive limit used by the scene client.
    if (reply->ByteSizeLong() > GRPC_DEFAULT_MAX_RECV_MESSAGE_LENGTH) {
      return {StatusCode::RESOURCE_EXHAUSTED,
              "Encoded inspection exceeds the gRPC receive limit. Request a smaller region."};
    }
  }
  catch (const ZException& e) {
    return {context->IsCancelled() ? StatusCode::CANCELLED : StatusCode::INVALID_ARGUMENT, e.what()};
  }
  return Status::OK;
}

Status
ZRpcTraceService::TraceProbe(grpc::ServerContext* context, const rpc::TraceProbeRequest* req, rpc::TracePeaks* reply)
{
  CHECK(req);
  CHECK(reply);
  if (!req->has_start() || !req->has_end() || !std::isfinite(req->threshold())) {
    return {StatusCode::INVALID_ARGUMENT, "Expected a probe segment and finite threshold"};
  }
  VoxelRead job;
  auto status = onUi(uiDispatcher(), context, &job, [source = req->source()](ZMainWindow& w, VoxelRead& out) {
    return prepareRead(*w.doc(), source, out);
  });
  if (!status.ok()) {
    return status;
  }
  job.segment.emplace(xyz(req->start()), xyz(req->end()));
  return probe(job, req->threshold(), *reply);
}

Status
ZRpcTraceService::TraceCreate(grpc::ServerContext* context, const rpc::TraceCreateRequest* req, rpc::TraceState* reply)
{
  CHECK(req);
  return onUi(uiDispatcher(), context, reply, [r = *req](ZMainWindow& w, rpc::TraceState& out) -> Status {
    std::shared_ptr<const ZImgPack> image;
    auto status = sourceImage(*w.doc(), r.source(), image);
    if (!status.ok()) {
      return status;
    }
    if (!r.has_soma() || !validPoint(image->imgInfo(), xyz(r.soma()), r.radius())) {
      return {StatusCode::INVALID_ARGUMENT, "Invalid soma position or radius"};
    }
    ZSwc swc;
    swc.appendRoot(SwcNode(1, ZSwc::SomaType, r.soma().x(), r.soma().y(), r.soma().z(), r.radius(), -1));
    auto& trees = w.doc()->swcDoc();
    const auto id = trees.addUnsavedTrace(std::move(swc));
    auto& tree = trees.swcPack(id);
    auto& session = TraceSession::get(tree);
    session.source = r.source();
    session.image = image;
    if (auto* view = w.get3DWindow(); view && view->engine()) {
      initializeTracedSwcView(*view->engine(), r.source().image_id(), id, trees.typeName());
    }
    writeState(out, tree, id);
    return Status::OK;
  });
}

Status ZRpcTraceService::TraceGet(grpc::ServerContext* context, const rpc::TraceGetRequest* req, rpc::TraceTree* reply)
{
  CHECK(req);
  return onUi(uiDispatcher(), context, reply, [r = *req](ZMainWindow& w, rpc::TraceTree& out) -> Status {
    auto& trees = w.doc()->swcDoc();
    if (!trees.hasObjWithID(r.tree_id())) {
      return {StatusCode::NOT_FOUND, "Unknown SWC"};
    }
    auto& tree = trees.swcPack(r.tree_id());
    writeState(*out.mutable_state(), tree, r.tree_id());
    if (r.offset() && r.expected_revision().empty()) {
      return {StatusCode::INVALID_ARGUMENT, "Pin subsequent pages to the first page's revision"};
    }
    if (!r.expected_revision().empty() && r.expected_revision() != out.state().version().revision()) {
      return {StatusCode::ABORTED, "SWC revision changed"};
    }
    const auto& nodes = tree.decomposedNodes();
    if (r.offset() > nodes.size()) {
      return {StatusCode::OUT_OF_RANGE, "Offset past end of tree"};
    }
    const size_t remaining = nodes.size() - r.offset();
    const size_t count = r.limit() ? std::min<uint64_t>(remaining, r.limit()) : remaining;
    std::unordered_map<const SwcNode*, size_t> index;
    for (size_t i = 0; i < nodes.size(); ++i) {
      index.emplace(&*nodes[i], i);
    }
    for (size_t i = r.offset(); i < r.offset() + count; ++i) {
      auto* node = out.add_nodes();
      node->set_index(i);
      if (!ZSwc::isRoot(nodes[i])) {
        node->set_parent_index(index.at(&*ZSwc::parent(nodes[i])));
      }
      writePoint(*node->mutable_point(), *nodes[i]);
    }
    return Status::OK;
  });
}

Status ZRpcTraceService::TracePreview(grpc::ServerContext* context,
                                      const rpc::TracePreviewRequest* req,
                                      rpc::TraceProposal* reply)
{
  CHECK(req);
  if (!req->has_parent_index() || !req->has_target() ||
      (req->method() != rpc::TracePreviewRequest::PLAIN && req->method() != rpc::TracePreviewRequest::SMART)) {
    return {StatusCode::INVALID_ARGUMENT, "Specify parent index, target and PLAIN or SMART"};
  }
  if (req->has_z_to_xy_ratio() && (req->method() != rpc::TracePreviewRequest::SMART ||
                                   !(req->z_to_xy_ratio() >= 1e-6 && req->z_to_xy_ratio() <= 1e6))) {
    return {StatusCode::INVALID_ARGUMENT, "Use a valid Z to XY spacing ratio with SMART only"};
  }
  const auto method = req->method() == rpc::TracePreviewRequest::PLAIN ? Method::Plain : Method::Smart;
  struct Job
  {
    std::weak_ptr<const ZImgPack::VoxelSource> image;
    ZImgInfo info;
    std::function<std::vector<SwcNode>()> compute;
  };
  Job job;
  auto status = onUi(uiDispatcher(), context, &job, [r = *req, method](ZMainWindow& w, Job& out) {
    return editTree(*w.doc(), r.version(), [&](ZSwcPack& tree, TraceSession& session) -> Status {
      std::shared_ptr<const ZImgPack> image;
      auto valid = sourceImage(*w.doc(), r.source(), image);
      if (!valid.ok()) {
        return valid;
      }
      out.image = image->acquireVoxelRead();
      if (session.source &&
          (session.source->image_id() != r.source().image_id() || session.source->channel() != r.source().channel() ||
           session.source->time() != r.source().time() || session.image.lock() != image)) {
        return {StatusCode::FAILED_PRECONDITION, "Wrong tracing source for this tree"};
      }
      if (r.parent_index() >= tree.decomposedNodes().size()) {
        return {StatusCode::OUT_OF_RANGE, "Invalid parent index"};
      }
      const auto& anchor = *tree.decomposedNodes()[r.parent_index()];
      out.info = image->imgInfo();
      const auto& info = out.info;
      // The native path fitter builds a dense histogram indexed by integer intensity.
      if (method == Method::Smart && info.voxelFormat != VoxelFormat::Unsigned) {
        return {StatusCode::FAILED_PRECONDITION, "SMART requires unsigned 8- or 16-bit intensity"};
      }
      const auto target = xyz(r.target());
      const glm::dvec3 start(anchor.x, anchor.y, anchor.z);
      if (!validPoint(info, target, r.radius()) || !validPoint(info, start, anchor.radius) || start == target) {
        return {StatusCode::INVALID_ARGUMENT, "Invalid parent or target geometry"};
      }
      out.compute = tree.prepareExtension(r.parent_index(),
                                          target,
                                          r.radius(),
                                          method,
                                          r.source().image_id(),
                                          r.source().channel(),
                                          r.source().time(),
                                          r.has_z_to_xy_ratio() ? std::optional(r.z_to_xy_ratio()) : std::nullopt);
      if (!out.compute) {
        return {StatusCode::FAILED_PRECONDITION, "Could not prepare branch"};
      }
      return Status::OK;
    });
  });
  if (!status.ok()) {
    return status;
  }
  std::vector<SwcNode> chain;
  try {
    chain = job.compute();
  }
  catch (const std::exception& e) {
    return {StatusCode::FAILED_PRECONDITION, e.what()};
  }
  if (chain.empty()) {
    return {StatusCode::FAILED_PRECONDITION, "No path found. Try a closer waypoint"};
  }
  const auto& info = job.info;
  for (const auto& node : chain) {
    if (!validPoint(info, {node.x, node.y, node.z}, node.radius)) {
      return {StatusCode::FAILED_PRECONDITION, "Fitted branch outside the image or invalid radius"};
    }
  }
  if (context->IsCancelled()) {
    return {StatusCode::CANCELLED, "Preview cancelled"};
  }
  Proposal proposal{uniqueId(), req->source(), job.image, req->parent_index(), method, std::move(chain)};
  return onUi(
    uiDispatcher(),
    context,
    reply,
    [version = req->version(), proposal = std::move(proposal)](ZMainWindow& w, rpc::TraceProposal& out) mutable {
      return editTree(*w.doc(), version, [&](ZSwcPack&, TraceSession& session) -> Status {
        auto& images = w.doc()->imgDoc();
        if (!images.hasObjWithID(proposal.source.image_id()) ||
            images.imgPackShared(proposal.source.image_id())->acquireVoxelRead() != proposal.image.lock()) {
          return {StatusCode::ABORTED, "Image changed during preview"};
        }
        *out.mutable_version() = version;
        out.set_proposal_id(proposal.id);
        for (const auto& node : proposal.chain) {
          writePoint(*out.add_chain(), node);
        }
        session.pending = std::move(proposal);
        return Status::OK;
      });
    });
}

Status
ZRpcTraceService::TraceCommit(grpc::ServerContext* context, const rpc::TraceCommitRequest* req, rpc::TraceState* reply)
{
  CHECK(req);
  return onUi(uiDispatcher(), context, reply, [r = *req](ZMainWindow& w, rpc::TraceState& out) {
    return useProposal(*w.doc(), r.version(), r.proposal_id(), [&](ZSwcPack& tree, Proposal& pending) {
      // Applying an edit clears the pending proposal via swcChanged.
      auto proposal = std::move(pending);
      tree.applyExtension(proposal.anchor, proposal.chain, proposal.method);
      writeState(out, tree, r.version().tree_id());
      return Status::OK;
    });
  });
}

Status ZRpcTraceService::TraceHistory(grpc::ServerContext* context,
                                      const rpc::TraceHistoryRequest* req,
                                      rpc::TraceState* reply)
{
  CHECK(req);
  return onUi(uiDispatcher(), context, reply, [r = *req](ZMainWindow& w, rpc::TraceState& out) {
    return editTree(*w.doc(), r.version(), [&](ZSwcPack& tree, TraceSession&) -> Status {
      auto* stack = tree.undoStack();
      switch (r.action()) {
        case rpc::TraceHistoryRequest::UNDO:
          if (!stack->canUndo()) {
            return {StatusCode::FAILED_PRECONDITION, "Nothing to undo"};
          }
          stack->undo();
          break;
        case rpc::TraceHistoryRequest::REDO:
          if (!stack->canRedo()) {
            return {StatusCode::FAILED_PRECONDITION, "Nothing to redo"};
          }
          stack->redo();
          break;
        default:
          return {StatusCode::INVALID_ARGUMENT, "Expected UNDO or REDO"};
      }
      writeState(out, tree, r.version().tree_id());
      return Status::OK;
    });
  });
}

} // namespace nim

#include "zrpctraceservice.moc"

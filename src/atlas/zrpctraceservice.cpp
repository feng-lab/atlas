#include "zrpctraceservice.h"

#include "z3dmainwindow.h"
#include "z3drenderingengine.h"
#include "zdoc.h"
#include "zimgdoc.h"
#include "zseedtrace.h"
#include "ztracesettings.h"
#include "zneutubetraceinteractive.h"
#include "zcancellation.h"
#include <folly/CancellationToken.h>
#include <algorithm>
#include <future>
#include "zimgpackvoxelvolume.h"
#include "zmainwindow.h"
#include "zqobjectthreadinvoker.h"
#include "zrpcuidispatcher.h"
#include "zswcdoc.h"
#include "ztraceprobe.h"
#include "ztraceinspectionplane.h"
#include "z3dtraceview.h"
#include <QtEndian>
#include <QUuid>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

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
  std::optional<Method> method; // present for a point-to-point extension
  TraceBranch branch;
};

// A document can reuse object IDs. Scope revision tokens and the pending
// alternatives to the actual tree, including edits made by the GUI.
class TraceSession final : public QObject
{
  Q_OBJECT

public:
  explicit TraceSession(ZSwcPack& pack)
    : QObject(&pack)
  {
    connect(&pack, &ZSwcPack::swcChanged, this, [this] {
      pending.clear();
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
  std::vector<Proposal> pending;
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

bool insideImage(const ZImgInfo& info, const glm::dvec3& p)
{
  // Base-image coordinates refer to voxel centers. Keep subvoxel points
  // within the outer faces and ensure rounding always yields a valid voxel.
  const glm::dvec3 dims(info.width, info.height, info.depth);
  return glm::all(glm::greaterThan(p, glm::dvec3(-0.5))) && glm::all(glm::lessThan(p, dims - 0.5));
}

bool validRadius(const ZImgInfo& info, double radius)
{
  return std::isfinite(radius) && radius >= 0 &&
         std::max(info.width, info.height) + 2 * radius + 3 <= std::numeric_limits<int>::max();
}

bool validPoint(const ZImgInfo& info, const glm::dvec3& pos, double radius)
{
  return insideImage(info, pos) && radius > 0 && validRadius(info, radius);
}

bool validEditGeometry(const glm::dvec3& pos,
                       double radius,
                       const std::optional<ZImgInfo>& info,
                       bool positionSupplied = true)
{
  // The editor permits zero radius. Keep the SWC bounding box representable
  // in integer coordinates even for standalone trees without an image.
  const double extent = std::numeric_limits<int>::max() - std::max(0.5, radius);
  return radius >= 0 && glm::all(glm::lessThanEqual(glm::abs(pos), glm::dvec3(extent))) &&
         (!info || (validRadius(*info, radius) && (!positionSupplied || insideImage(*info, pos))));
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
Status withTree(ZDoc& doc, const rpc::TraceVersion& version, F use)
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
  return use(tree, session);
}

template<typename F>
Status editTree(ZDoc& doc, const rpc::TraceVersion& version, F edit)
{
  return withTree(doc, version, [&](ZSwcPack& tree, TraceSession& session) -> Status {
    if (tree.isLocked()) {
      return {StatusCode::FAILED_PRECONDITION, "SWC is locked"};
    }
    return edit(tree, session);
  });
}

// Keep one projection per image view. Aliases can share the pack but have
// different transforms. A normal screenshot or camera edit leaves this intact.
class TraceImageSession final : public QObject
{
  Q_OBJECT

public:
  explicit TraceImageSession(ZImgPack& pack, size_t id)
    : QObject(&pack)
  {
    setObjectName(QString::number(id));
  }

  static TraceImageSession* find(const ZImgPack& image, size_t id)
  {
    return image.findChild<TraceImageSession*>(QString::number(id), Qt::FindDirectChildrenOnly);
  }

  static TraceImageSession& get(ZImgPack& image, size_t id)
  {
    auto* saved = find(image, id);
    return saved ? *saved : *new TraceImageSession(image, id);
  }

  std::vector<Proposal> pending; // proposals for a new tree
  std::string frameId;
  size_t channel = 0;
  std::weak_ptr<const ZImgPack::VoxelSource> source;
  std::shared_ptr<const Z3DTraceView> view;
};

bool sameSource(const rpc::TraceSource& a, const rpc::TraceSource& b)
{
  return a.image_id() == b.image_id() && a.channel() == b.channel() && a.time() == b.time();
}

template<typename F>
Status useProposal(ZDoc& doc,
                   /*nullable*/ const rpc::TraceVersion* version,
                   const rpc::TraceSource& newSource,
                   const std::string& id,
                   F action)
{
  auto& images = doc.imgDoc();
  const auto use = [&](/*nullable*/ ZSwcPack* tree, std::vector<Proposal>& batch) -> Status {
    auto it = std::find_if(batch.begin(), batch.end(), [&](const auto& p) {
      return p.id == id;
    });
    if (it == batch.end() || (!tree && !sameSource(it->source, newSource))) {
      return {StatusCode::ABORTED, "Unknown or superseded branch proposal"};
    }
    const auto imageId = it->source.image_id();
    if (!images.hasObjWithID(imageId) || images.imgPackShared(imageId)->acquireVoxelRead() != it->image.lock()) {
      return {StatusCode::ABORTED, "Source image changed"};
    }
    return action(tree, *it);
  };
  if (version) {
    return editTree(doc, *version, [&](ZSwcPack& tree, TraceSession& session) {
      return use(&tree, session.pending);
    });
  }
  const auto idImage = newSource.image_id();
  auto* state =
    images.hasObjWithID(idImage) ? TraceImageSession::find(*images.imgPackShared(idImage), idImage) : nullptr;
  if (!state) {
    return {StatusCode::ABORTED, "No new-tree proposal on this image"};
  }
  return use(nullptr, state->pending);
}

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

void addTrace(ZMainWindow& w, const rpc::TraceSource& source, ZSwc swc, rpc::TraceState& out)
{
  auto& trees = w.doc()->swcDoc();
  const auto id = trees.addUnsavedTrace(std::move(swc));
  auto& tree = trees.swcPack(id);
  auto& session = TraceSession::get(tree);
  session.source = source;
  session.image = w.doc()->imgDoc().imgPackShared(source.image_id());
  if (auto* view = w.get3DWindow(); view && view->engine()) {
    initializeTracedSwcView(*view->engine(), source.image_id(), id, trees.typeName());
  }
  writeState(out, tree, id);
}

bool indexTriple(const rpc::Vec3& v)
{
  const auto p = xyz(v);
  return glm::all(glm::greaterThanEqual(p, glm::dvec3(0))) &&
         glm::all(glm::lessThanEqual(p, glm::dvec3(std::numeric_limits<int>::max()))) && p == glm::floor(p);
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
    auto* saved = &TraceImageSession::get(*w.doc()->imgDoc().imgPackShared(id), id);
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
    const auto* saved = TraceImageSession::find(*w.doc()->imgDoc().imgPackShared(id), id);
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

namespace {

struct Inspection : VoxelRead
{
  std::vector<glm::dvec3> path;
};

Status prepareInspection(ZRpcUiDispatcher* dispatcher,
                         grpc::ServerContext* context,
                         const rpc::TraceInspectRequest& req,
                         Inspection& job)
{
  if (!req.has_center() || !req.has_radius() || !indexTriple(req.center()) || !indexTriple(req.radius()) ||
      !indexTriple(req.slab_radius())) {
    return {StatusCode::INVALID_ARGUMENT, "Expected nonnegative integer voxel indices and radii"};
  }
  const bool hasProposal = !req.proposal_id().empty();
  if (req.has_preview_version() && !hasProposal) {
    return {StatusCode::INVALID_ARGUMENT, "A branch overlay requires a proposal ID"};
  }
  return onUi(dispatcher, context, &job, [r = req](ZMainWindow& w, Inspection& out) {
    auto valid = prepareRead(*w.doc(), r.source(), out);
    if (!valid.ok() || r.proposal_id().empty()) {
      return valid;
    }
    return useProposal(*w.doc(),
                       r.has_preview_version() ? &r.preview_version() : nullptr,
                       r.source(),
                       r.proposal_id(),
                       [&](/*nullable*/ ZSwcPack* tree, const Proposal& proposal) -> Status {
                         if (!sameSource(r.source(), proposal.source)) {
                           return {StatusCode::FAILED_PRECONDITION, "Overlay and inspection sources differ"};
                         }
                         if (proposal.branch.anchor) {
                           CHECK(tree);
                           const auto& parent = *tree->decomposedNodes()[*proposal.branch.anchor];
                           out.path.emplace_back(parent.x, parent.y, parent.z);
                         }
                         for (const auto& point : proposal.branch.chain) {
                           out.path.emplace_back(point.x, point.y, point.z);
                         }
                         return Status::OK;
                       });
  });
}

ZTraceInspection projectInspection(grpc::ServerContext& context,
                                   const rpc::TraceInspectRequest& req,
                                   const ZVoxelVolume& volume,
                                   rpc::TraceInspection& reply,
                                   std::optional<uint64_t> pixelLimit = std::nullopt)
{
  std::optional<glm::dvec2> window;
  if (req.has_window()) {
    window.emplace(req.window().low(), req.window().high());
  }
  auto views = traceInspection(
    volume,
    glm::ivec3(xyz(req.center())),
    glm::ivec3(xyz(req.radius())),
    glm::ivec3(xyz(req.slab_radius())),
    window,
    [&context] {
      return context.IsCancelled();
    },
    pixelLimit);
  *reply.mutable_source() = req.source();
  *reply.mutable_center() = req.center();
  *reply.mutable_slab_radius() = req.slab_radius();
  writeXYZ(*reply.mutable_origin(), glm::dvec3(views.origin));
  writeXYZ(*reply.mutable_size(), glm::dvec3(views.size));
  writeXYZ(*reply.mutable_spacing(), {volume.voxelSizeX(), volume.voxelSizeY(), volume.voxelSizeZ()});
  reply.mutable_window()->set_low(views.window.x);
  reply.mutable_window()->set_high(views.window.y);
  return views;
}

Status inspectionStatus(grpc::ServerContext& context, auto work)
{
  try {
    return work();
  }
  catch (const ZException& e) {
    return {context.IsCancelled() ? StatusCode::CANCELLED : StatusCode::INVALID_ARGUMENT, e.what()};
  }
  catch (const std::bad_alloc&) {
    return {StatusCode::RESOURCE_EXHAUSTED, "Insufficient memory for inspection. Request a smaller region."};
  }
  catch (const std::exception& e) {
    return {StatusCode::INTERNAL, e.what()};
  }
}

using LayerStream = grpc::ServerReaderWriter<rpc::TraceLayerChunk, rpc::TraceLayerRequest>;

bool writeLayer(LayerStream& stream, rpc::TraceLayerChunk::Plane plane, const QByteArray& png)
{
  // Leave room for the per-chunk offsets, plane ID and gRPC framing.
  constexpr qsizetype chunkBytes = GRPC_DEFAULT_MAX_RECV_MESSAGE_LENGTH / 2;
  rpc::TraceLayerChunk chunk;
  chunk.set_plane(plane);
  chunk.set_total_size(png.size());
  for (qsizetype offset = 0; offset < png.size();) {
    const auto length = std::min(chunkBytes, png.size() - offset);
    chunk.set_offset(offset);
    chunk.set_data(png.constData() + offset, length);
    if (!stream.Write(chunk)) {
      return false;
    }
    offset += length;
  }
  return true;
}

} // namespace

Status ZRpcTraceService::TraceInspect(grpc::ServerContext* context,
                                      const rpc::TraceInspectRequest* req,
                                      rpc::TraceInspection* reply)
{
  CHECK(context);
  CHECK(req);
  CHECK(reply);
  return inspectionStatus(*context, [&]() -> Status {
    Inspection job;
    auto status = prepareInspection(uiDispatcher(), context, *req, job);
    if (!status.ok()) {
      return status;
    }
    // Bound the unary request's temporary storage before projection, then
    // check the actual message including color, compression and metadata.
    const auto views = projectInspection(*context, *req, *job.volume, *reply, GRPC_DEFAULT_MAX_RECV_MESSAGE_LENGTH);
    const auto [xy, xz, yz] = ZTraceInspectionPlane::planes(views);
    reply->set_xy_png(xy.png(job.path).toStdString());
    reply->set_xz_png(xz.png(job.path).toStdString());
    reply->set_yz_png(yz.png(job.path).toStdString());
    if (reply->ByteSizeLong() > GRPC_DEFAULT_MAX_RECV_MESSAGE_LENGTH) {
      return {StatusCode::RESOURCE_EXHAUSTED,
              "Encoded inspection exceeds the gRPC receive limit. Request a smaller region."};
    }
    return Status::OK;
  });
}

Status ZRpcTraceService::TraceInspectLayers(grpc::ServerContext* context, LayerStream* stream)
{
  CHECK(context);
  CHECK(stream);
  return inspectionStatus(*context, [&]() -> Status {
    rpc::TraceLayerRequest part;
    if (!stream->Read(&part) || !part.has_header() || part.nodes_size() || part.trial_size() ||
        !part.header().has_source() || part.header().has_preview_version() || !part.header().proposal_id().empty()) {
      return {StatusCode::INVALID_ARGUMENT, "Expected only an inspection header without a live proposal"};
    }
    const auto req = std::move(*part.mutable_header());
    // Saved fits may extend outside the volume. Enforce the editor's
    // representable coordinate range, leaving clipping to the projection.
    std::vector<ZTraceInspectionPlane::Node> nodes;
    std::vector<glm::dvec3> trial;
    while (stream->Read(&part)) {
      if (part.has_header() || (!part.nodes_size() && !part.trial_size())) {
        return {StatusCode::INVALID_ARGUMENT, "Expected a nonempty inspection geometry chunk"};
      }
      for (const auto& node : part.nodes()) {
        if (!node.has_position() || !validEditGeometry(xyz(node.position()), 0, std::nullopt) ||
            (node.has_parent_index() && node.parent_index() >= nodes.size())) {
          return {StatusCode::INVALID_ARGUMENT, "Expected a valid position and an optional earlier parent index"};
        }
        nodes.push_back({xyz(node.position()), node.has_parent_index() ? size_t(node.parent_index()) : nodes.size()});
      }
      for (const auto& point : part.trial()) {
        if (!validEditGeometry(xyz(point), 0, std::nullopt)) {
          return {StatusCode::INVALID_ARGUMENT, "Invalid inspection trial point"};
        }
        trial.push_back(xyz(point));
      }
    }
    if (context->IsCancelled()) {
      return Status::CANCELLED;
    }
    using Chunk = rpc::TraceLayerChunk;
    Chunk header;
    // A voxel read prevents saving the image. Hold it only for projection,
    // never while waiting for a client to send geometry or receive PNGs.
    Inspection job;
    auto status = prepareInspection(uiDispatcher(), context, req, job);
    if (!status.ok()) {
      return status;
    }
    const auto views = projectInspection(*context, req, *job.volume, *header.mutable_header());
    job.volume.reset();
    job.read.reset();
    if (!stream->Write(header)) {
      return Status::CANCELLED;
    }
    const auto [xy, xz, yz] = ZTraceInspectionPlane::planes(views);
    const auto send = [&](const ZTraceInspectionPlane& plane, Chunk::Plane raw, Chunk::Plane marked) {
      return !context->IsCancelled() && writeLayer(*stream, raw, plane.png()) && !context->IsCancelled() &&
             writeLayer(*stream, marked, plane.overlayPng(nodes, trial));
    };
    return send(xy, Chunk::XY, Chunk::XY_OVERLAY) && send(xz, Chunk::XZ, Chunk::XZ_OVERLAY) &&
               send(yz, Chunk::YZ, Chunk::YZ_OVERLAY)
             ? Status::OK
             : Status::CANCELLED;
  });
}

Status ZRpcTraceService::TraceVoxels(grpc::ServerContext* context,
                                     const rpc::TraceVoxelsRequest* req,
                                     grpc::ServerWriter<rpc::TraceVoxelChunk>* writer)
{
  CHECK(req);
  CHECK(writer);
  if (!req->has_origin() || !indexTriple(req->origin()) || !indexTriple(req->size()) ||
      glm::any(glm::lessThanEqual(xyz(req->size()), glm::dvec3(0)))) {
    return {StatusCode::INVALID_ARGUMENT, "Expected a nonnegative integer origin and positive integer size"};
  }

  // Pin the same source across the whole stream, including disk-backed reads.
  VoxelRead job;
  auto status = onUi(uiDispatcher(), context, &job, [source = req->source()](ZMainWindow& w, VoxelRead& out) {
    return prepareRead(*w.doc(), source, out);
  });
  if (!status.ok()) {
    return status;
  }
  const auto& volume = *job.volume;
  const glm::dvec3 extent(volume.width(), volume.height(), volume.depth());
  const auto end = xyz(req->origin()) + xyz(req->size());
  if (glm::any(glm::greaterThan(end, extent))) {
    return {StatusCode::OUT_OF_RANGE, "Requested voxel box extends outside the image"};
  }
  const glm::ivec3 lo(xyz(req->origin()));
  const glm::ivec3 hi(end);
  rpc::TraceVoxelChunk chunk;
  writeXYZ(*chunk.mutable_volume_size(), extent);
  writeXYZ(*chunk.mutable_spacing(), {volume.voxelSizeX(), volume.voxelSizeY(), volume.voxelSizeZ()});

  // Leave room for metadata and framing. Bound each message independently
  // of the requested box so neither the volume nor even a row must fit.
  constexpr size_t chunkBytes = GRPC_DEFAULT_MAX_RECV_MESSAGE_LENGTH / 2;
  auto send = [&]<typename T>(rpc::TraceVoxelChunk::Scalar scalar) -> Status {
    static_assert(chunkBytes > 0 && chunkBytes % sizeof(T) == 0);
    chunk.set_scalar(scalar);
    auto& data = *chunk.mutable_data();
    for (int z = lo.z; z < hi.z; ++z) {
      for (int y = lo.y; y < hi.y; ++y) {
        for (int x = lo.x; x < hi.x;) {
          if (context->IsCancelled()) {
            return Status::CANCELLED;
          }
          const size_t count = std::min<size_t>(hi.x - x, (chunkBytes - data.size()) / sizeof(T));
          const size_t start = data.size();
          data.resize(start + count * sizeof(T));
          for (size_t i = 0; i < count; ++i, ++x) {
            qToLittleEndian(static_cast<T>(volume.valueAsDouble(x, y, z)), data.data() + start + i * sizeof(T));
          }
          if (data.size() == chunkBytes) {
            if (!writer->Write(chunk)) {
              return Status::CANCELLED;
            }
            data.clear();
          }
        }
      }
    }
    return data.empty() || writer->Write(chunk) ? Status::OK : Status::CANCELLED;
  };
  using Chunk = rpc::TraceVoxelChunk;
  try {
    switch (volume.valueType()) {
      case ZVoxelValueType::Uint8:
        return send.operator()<quint8>(Chunk::U8);
      case ZVoxelValueType::Uint16:
        return send.operator()<quint16>(Chunk::U16);
      case ZVoxelValueType::Float32:
        return send.operator()<float>(Chunk::F32);
      case ZVoxelValueType::Float64:
        return send.operator()<double>(Chunk::F64);
    }
  }
  catch (const ZException& e) {
    return {StatusCode::INTERNAL, e.what()};
  }
  return {StatusCode::UNIMPLEMENTED, "Unsupported tracing voxel type"};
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
    addTrace(w, r.source(), std::move(swc), out);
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

namespace {

// Snapshot one source and host for the entire batch. Only a compact chain
// survives review. Each native trial works on a private copy of the host.
struct SeedJob
{
  std::optional<ZTraceSignal> signal;
  std::optional<ZSwc> host;
  TraceConfig config;
  double ratio = 1.;
  SeedTraceOptions options;
};

Status prepareSeeds(ZDoc& doc, const rpc::TraceSeedPreviewRequest& req, SeedJob& job)
{
  const auto& src = req.source();
  std::shared_ptr<const ZImgPack> image;
  auto status = sourceImage(doc, src, image);
  if (!status.ok()) {
    return status;
  }
  const auto info = image->imgInfo();
  for (const auto& seed : req.seeds()) {
    if (!insideImage(info, xyz(seed))) {
      return {StatusCode::INVALID_ARGUMENT, "Seed outside source image"};
    }
  }
  const auto& settings = doc.traceSettings();
  job.config = interactiveTraceConfig(settings);
  job.ratio = req.has_z_to_xy_ratio() ? req.z_to_xy_ratio()
                                      : interactiveTraceZToXYRatio(settings, src.image_id(), src.channel(), info);
  if (!(job.ratio >= 1e-6 && job.ratio <= 1e6)) {
    return {StatusCode::INVALID_ARGUMENT, "Invalid Z to XY spacing ratio"};
  }
  job.signal.emplace(image, src.channel(), src.time());
  if (req.has_version()) {
    return editTree(doc, req.version(), [&](ZSwcPack& tree, TraceSession& session) -> Status {
      if (session.source && (!sameSource(*session.source, src) || session.image.lock() != image)) {
        return {StatusCode::FAILED_PRECONDITION, "Wrong tracing source for this tree"};
      }
      job.host.emplace(tree.swc());
      return Status::OK;
    });
  }
  return Status::OK;
}

void writeSeedFit(rpc::TraceSeedFit& out, const SeedTraceDiagnostics& fit, bool fitOnly)
{
  writeXYZ(*out.mutable_center(), {fit.center[0], fit.center[1], fit.center[2]});
  writeXYZ(*out.mutable_axis(), {fit.axis[0], fit.axis[1], fit.axis[2]});
  out.set_radius(fit.radius);
  if (std::isfinite(fit.correlation)) {
    out.set_correlation(fit.correlation);
  }
  if (std::isfinite(fit.innerSignal)) {
    out.set_inner_signal(fit.innerSignal);
  }
  if (std::isfinite(fit.outerSignal)) {
    out.set_outer_signal(fit.outerSignal);
  }
  if (std::isfinite(fit.validFraction)) {
    out.set_valid_fraction(fit.validFraction);
  }
  if (fitOnly) {
    return;
  }
  out.set_backward_status(std::string(enumToString(fit.backwardStatus)));
  out.set_forward_status(std::string(enumToString(fit.forwardStatus)));
}

void seedCandidate(const SeedJob& job,
                   const rpc::TraceSeedPreviewRequest& req,
                   const rpc::Vec3& position,
                   const folly::CancellationToken& token,
                   rpc::TraceProposal& out,
                   /*nullable*/ std::vector<Proposal>* pending)
{
  *out.mutable_seed_source() = req.source();
  if (job.host) {
    *out.mutable_version() = req.version();
  }
  const std::array<double, 3> seed{position.x(), position.y(), position.z()};
  auto [trace, nativeNodes] =
    traceInteractiveSeed(*job.signal, job.host ? &*job.host : nullptr, seed, job.config, job.ratio, token, job.options);
  auto& fit = *out.mutable_seed_fit();
  *fit.mutable_seed() = position;
  fit.set_z_to_xy_ratio(job.ratio);
  fit.set_fit_scale(job.options.fitScale);
  fit.set_seed_relative(req.seed_relative());
  if (trace.diagnostics) {
    writeSeedFit(fit, *trace.diagnostics, req.fit_only());
    if (req.fit_only()) {
      return;
    }
  }
  if (!trace.swc || !trace.newNodes) {
    out.set_rejection("No branch survived tracing and trimming");
    return;
  }
  fit.set_native_nodes(nativeNodes);
  Proposal proposal{{},
                    req.source(),
                    job.signal->read,
                    std::nullopt,
                    seedTraceBranch(*trace.swc, job.host.has_value())};
  if (proposal.branch.chain.empty()) {
    out.set_rejection("No new seed points");
    return;
  }
  if (proposal.branch.anchor) {
    CHECK_LT(*proposal.branch.anchor, job.host->size());
    out.set_parent_index(*proposal.branch.anchor);
  }
  for (const auto& node : proposal.branch.chain) {
    writePoint(*out.add_chain(), node);
  }
  if (pending) {
    proposal.id = uniqueId();
    out.set_proposal_id(proposal.id);
    pending->push_back(std::move(proposal));
  }
}

// Separate RPCs ensure that even clients talking to older servers cannot
// accidentally replace another worker's pending proposals.
enum class PreviewMode
{
  Evaluate,
  Store
};

Status previewSeeds(ZRpcUiDispatcher* dispatcher,
                    PreviewMode mode,
                    grpc::ServerContext* context,
                    const rpc::TraceSeedPreviewRequest* req,
                    rpc::TraceSeedBatch* reply)
{
  CHECK(req);
  CHECK(reply);
  const double fitScale = req->has_fit_scale() ? req->fit_scale() : 1.;
  if (!isValidSeedFitScale(fitScale)) {
    return {StatusCode::INVALID_ARGUMENT, "Unsupported seed fitting scale"};
  }
  if (req->has_version() && (fitScale != 1. || req->seed_relative())) {
    return {StatusCode::INVALID_ARGUMENT, "Wider or seed-relative trials require an independent trace without a host"};
  }
  if (req->seeds().empty() || (req->has_seed_radius() && !isValidSeedRadius(req->seed_radius() / fitScale))) {
    return {StatusCode::INVALID_ARGUMENT, "Expected at least one seed and a valid initial radius"};
  }
  if (req->fit_only() && (req->has_version() || req->dense_output() || mode == PreviewMode::Evaluate)) {
    return {StatusCode::INVALID_ARGUMENT, "A local fit has no host tree or output branch"};
  }
  SeedJob job;
  auto status = onUi(dispatcher, context, &job, [r = *req](ZMainWindow& w, SeedJob& out) {
    return prepareSeeds(*w.doc(), r, out);
  });
  if (!status.ok()) {
    return status;
  }
  job.options.mode = req->fit_only() ? SeedTraceMode::FitOnly : SeedTraceMode::TraceWithDiagnostics;
  job.options.fitScale = fitScale;
  job.options.frame = req->seed_relative() ? SeedTraceFrame::SeedRelative : SeedTraceFrame::Image;
  job.options.denseOutput = req->dense_output();
  if (req->has_seed_radius()) {
    job.options.radius = req->seed_radius();
  }
  std::vector<Proposal> pending;
  rpc::TraceSeedBatch results;
  try {
    // The synchronous gRPC service owns context until return. Bridge its
    // deadline to the existing native cancellation checks, including mid-chain.
    folly::CancellationSource cancellation;
    auto task = std::async(std::launch::async, [&] {
      auto token = cancellation.getToken();
      size_t bytes = 0;
      for (const auto& seed : req->seeds()) {
        maybeCancel(token);
        auto& candidate = *results.add_candidates();
        seedCandidate(job, *req, seed, token, candidate, mode == PreviewMode::Store ? &pending : nullptr);
        bytes += candidate.ByteSizeLong();
        if (bytes > GRPC_DEFAULT_MAX_RECV_MESSAGE_LENGTH) {
          break;
        }
      }
    });
    while (task.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
      if (context->IsCancelled()) {
        cancellation.requestCancellation();
        break;
      }
    }
    task.get();
  }
  catch (const ZCancellationException&) {
    return {StatusCode::CANCELLED, "Seed preview cancelled"};
  }
  catch (const std::exception& e) {
    return {StatusCode::FAILED_PRECONDITION, e.what()};
  }
  if (context->IsCancelled()) {
    return {StatusCode::CANCELLED, "Seed preview cancelled"};
  }
  if (results.ByteSizeLong() > GRPC_DEFAULT_MAX_RECV_MESSAGE_LENGTH) {
    return {StatusCode::RESOURCE_EXHAUSTED, "Request fewer seeds or use resampled output"};
  }
  // Publish only a complete batch and only if the document is still current.
  return onUi(dispatcher,
              context,
              reply,
              [src = req->source(),
               results = std::move(results),
               image = std::weak_ptr(job.signal->read),
               store = mode == PreviewMode::Store && !req->fit_only(),
               host = req->has_version() ? std::optional(req->version()) : std::nullopt,
               batch = std::move(pending)](ZMainWindow& w, rpc::TraceSeedBatch& out) mutable -> Status {
                auto& images = w.doc()->imgDoc();
                if (!images.hasObjWithID(src.image_id()) ||
                    images.imgPackShared(src.image_id())->acquireVoxelRead() != image.lock()) {
                  return {StatusCode::ABORTED, "Image changed during seed preview"};
                }
                out = std::move(results);
                if (host) {
                  return editTree(*w.doc(), *host, [&](ZSwcPack&, TraceSession& session) {
                    if (store) {
                      session.pending = std::move(batch);
                    }
                    return Status::OK;
                  });
                }
                if (store) {
                  TraceImageSession::get(*images.imgPackShared(src.image_id()), src.image_id()).pending =
                    std::move(batch);
                }
                return Status::OK;
              });
}

Status previewExtension(ZRpcUiDispatcher* dispatcher,
                        PreviewMode mode,
                        grpc::ServerContext* context,
                        const rpc::TracePreviewRequest* req,
                        rpc::TraceProposal* reply)
{
  CHECK(req);
  if (!req->has_parent_index() || (req->has_target() ? req->landmarks_size() != 0 : req->landmarks_size() < 2)) {
    return {StatusCode::INVALID_ARGUMENT, "Specify a parent and either one target or an ordered list of landmarks"};
  }
  Method method;
  switch (req->method()) {
    case rpc::TracePreviewRequest::PLAIN:
      method = Method::Plain;
      break;
    case rpc::TracePreviewRequest::SMART:
      method = Method::Smart;
      break;
    case rpc::TracePreviewRequest::SMART_PINNED:
      method = Method::SmartPinned;
      break;
    default:
      return {StatusCode::INVALID_ARGUMENT, "Specify PLAIN, SMART or SMART_PINNED"};
  }
  if (req->landmarks_size() && method != Method::SmartPinned) {
    return {StatusCode::INVALID_ARGUMENT, "Multiple landmarks require SMART_PINNED"};
  }
  if (req->has_z_to_xy_ratio() &&
      (method == Method::Plain || !(req->z_to_xy_ratio() >= 1e-6 && req->z_to_xy_ratio() <= 1e6))) {
    return {StatusCode::INVALID_ARGUMENT, "Use a valid Z to XY spacing ratio with SMART or SMART_PINNED"};
  }
  struct Job
  {
    std::weak_ptr<const ZImgPack::VoxelSource> image;
    ZSwcPack::ExtensionWork compute;
  };
  Job job;
  auto status = onUi(dispatcher, context, &job, [r = *req, method](ZMainWindow& w, Job& out) {
    return editTree(*w.doc(), r.version(), [&](ZSwcPack& tree, TraceSession& session) -> Status {
      std::shared_ptr<const ZImgPack> image;
      auto valid = sourceImage(*w.doc(), r.source(), image);
      if (!valid.ok()) {
        return valid;
      }
      out.image = image->acquireVoxelRead();
      if (session.source && (!sameSource(*session.source, r.source()) || session.image.lock() != image)) {
        return {StatusCode::FAILED_PRECONDITION, "Wrong tracing source for this tree"};
      }
      if (r.parent_index() >= tree.decomposedNodes().size()) {
        return {StatusCode::OUT_OF_RANGE, "Invalid parent index"};
      }
      const auto& anchor = *tree.decomposedNodes()[r.parent_index()];
      const auto info = image->imgInfo();
      // The native path fitter builds a dense histogram indexed by integer intensity.
      if (method != Method::Plain && info.voxelFormat != VoxelFormat::Unsigned) {
        return {StatusCode::FAILED_PRECONDITION, "Smart tracing requires unsigned 8- or 16-bit intensity"};
      }
      glm::dvec3 previous(anchor.x, anchor.y, anchor.z);
      if (method != Method::Plain && !validPoint(info, previous, anchor.radius)) {
        return {StatusCode::INVALID_ARGUMENT, "Invalid parent geometry"};
      }
      std::vector<glm::dvec3> targets;
      const int count = r.has_target() ? 1 : r.landmarks_size();
      targets.reserve(count);
      for (int i = 0; i < count; ++i) {
        const auto target = xyz(r.has_target() ? r.target() : r.landmarks(i));
        if (!validPoint(info, target, r.radius()) || target == previous) {
          return {StatusCode::INVALID_ARGUMENT, "Invalid target geometry at index " + std::to_string(i)};
        }
        targets.push_back(target);
        previous = target;
      }
      out.compute = tree.prepareExtension(r.parent_index(),
                                          std::move(targets),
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
    chain = job.compute([context] {
      return context->IsCancelled();
    });
  }
  catch (const std::exception& e) {
    return {StatusCode::FAILED_PRECONDITION, e.what()};
  }
  if (context->IsCancelled()) {
    return {StatusCode::CANCELLED, "Preview cancelled"};
  }
  if (chain.empty()) {
    if (method == Method::SmartPinned) {
      return {StatusCode::FAILED_PRECONDITION, "No distinct fitted path to the pinned target. Check the waypoints"};
    }
    return {StatusCode::FAILED_PRECONDITION, "No path found. Try a closer waypoint"};
  }
  Proposal proposal{
    {},
    req->source(),
    job.image,
    method,
    {req->parent_index(), std::move(chain)}
  };
  return onUi(
    dispatcher,
    context,
    reply,
    [version = req->version(), mode, proposal = std::move(proposal)](ZMainWindow& w, rpc::TraceProposal& out) mutable {
      return editTree(*w.doc(), version, [&](ZSwcPack&, TraceSession& session) -> Status {
        auto& images = w.doc()->imgDoc();
        if (!images.hasObjWithID(proposal.source.image_id()) ||
            images.imgPackShared(proposal.source.image_id())->acquireVoxelRead() != proposal.image.lock()) {
          return {StatusCode::ABORTED, "Image changed during preview"};
        }
        *out.mutable_version() = version;
        out.set_parent_index(*proposal.branch.anchor);
        for (const auto& node : proposal.branch.chain) {
          writePoint(*out.add_chain(), node);
        }
        if (mode == PreviewMode::Store) {
          proposal.id = uniqueId();
          out.set_proposal_id(proposal.id);
        }
        if (out.ByteSizeLong() > GRPC_DEFAULT_MAX_RECV_MESSAGE_LENGTH) {
          return {StatusCode::RESOURCE_EXHAUSTED, "Trace preview exceeds the reply limit. Request a shorter path"};
        }
        if (mode == PreviewMode::Store) {
          session.pending.clear();
          session.pending.push_back(std::move(proposal));
        }
        return Status::OK;
      });
    });
}

} // namespace

Status ZRpcTraceService::TraceSeedPreview(grpc::ServerContext* context,
                                          const rpc::TraceSeedPreviewRequest* req,
                                          rpc::TraceSeedBatch* reply)
{
  return previewSeeds(uiDispatcher(), PreviewMode::Store, context, req, reply);
}

Status ZRpcTraceService::TraceEvaluateSeeds(grpc::ServerContext* context,
                                            const rpc::TraceSeedPreviewRequest* req,
                                            rpc::TraceSeedBatch* reply)
{
  return previewSeeds(uiDispatcher(), PreviewMode::Evaluate, context, req, reply);
}

Status ZRpcTraceService::TracePreview(grpc::ServerContext* context,
                                      const rpc::TracePreviewRequest* req,
                                      rpc::TraceProposal* reply)
{
  return previewExtension(uiDispatcher(), PreviewMode::Store, context, req, reply);
}

Status ZRpcTraceService::TraceEvaluate(grpc::ServerContext* context,
                                       const rpc::TracePreviewRequest* req,
                                       rpc::TraceProposal* reply)
{
  return previewExtension(uiDispatcher(), PreviewMode::Evaluate, context, req, reply);
}

Status
ZRpcTraceService::TraceCommit(grpc::ServerContext* context, const rpc::TraceCommitRequest* req, rpc::TraceState* reply)
{
  CHECK(req);
  if (req->has_version() == req->has_new_tree_source() || req->proposal_id().empty()) {
    return {StatusCode::INVALID_ARGUMENT, "Specify the proposal and either a host revision or a new tree source"};
  }
  return onUi(uiDispatcher(), context, reply, [r = *req](ZMainWindow& w, rpc::TraceState& out) {
    return useProposal(*w.doc(),
                       r.has_version() ? &r.version() : nullptr,
                       r.new_tree_source(),
                       r.proposal_id(),
                       [&](/*nullable*/ ZSwcPack* tree, Proposal& pending) -> Status {
                         if (tree && !pending.branch.anchor && !r.allow_disconnected()) {
                           return {StatusCode::FAILED_PRECONDITION,
                                   "Seed did not attach. Review it before accepting a separate root"};
                         }
                         // Applying an edit clears the whole batch via swcChanged.
                         auto proposal = std::move(pending);
                         if (!tree) {
                           const auto imageId = proposal.source.image_id();
                           TraceImageSession::get(*w.doc()->imgDoc().imgPackShared(imageId), imageId).pending.clear();
                           ZSwc swc;
                           proposal.branch.appendTo(swc, swc.end(), false);
                           addTrace(w, proposal.source, std::move(swc), out);
                         } else {
                           if (proposal.method) {
                             tree->applyExtension(*proposal.branch.anchor, proposal.branch.chain, *proposal.method);
                           } else {
                             tree->applySeedBranch(proposal.branch);
                           }
                           writeState(out, *tree, r.version().tree_id());
                         }
                         return Status::OK;
                       });
  });
}

Status
ZRpcTraceService::TraceReroot(grpc::ServerContext* context, const rpc::TraceRerootRequest* req, rpc::TraceState* reply)
{
  CHECK(req);
  if (!req->has_node_index()) {
    return {StatusCode::INVALID_ARGUMENT, "Specify the new root index"};
  }
  return onUi(uiDispatcher(), context, reply, [r = *req](ZMainWindow& w, rpc::TraceState& out) {
    return editTree(*w.doc(), r.version(), [&](ZSwcPack& tree, TraceSession&) -> Status {
      const auto& nodes = tree.decomposedNodes();
      if (r.node_index() >= nodes.size()) {
        return {StatusCode::OUT_OF_RANGE, "Invalid root index"};
      }
      tree.rerootComponent(nodes[r.node_index()]);
      writeState(out, tree, r.version().tree_id());
      return Status::OK;
    });
  });
}

Status ZRpcTraceService::TraceConnect(grpc::ServerContext* context,
                                      const rpc::TraceConnectRequest* req,
                                      rpc::TraceState* reply)
{
  CHECK(req);
  if (!req->has_parent_index() || !req->has_child_index()) {
    return {StatusCode::INVALID_ARGUMENT, "Specify both endpoints of the connection"};
  }
  return onUi(uiDispatcher(), context, reply, [r = *req](ZMainWindow& w, rpc::TraceState& out) {
    return editTree(*w.doc(), r.version(), [&](ZSwcPack& tree, TraceSession&) -> Status {
      const auto& nodes = tree.decomposedNodes();
      if (r.parent_index() >= nodes.size() || r.child_index() >= nodes.size()) {
        return {StatusCode::OUT_OF_RANGE, "Invalid connection endpoint"};
      }
      if (!tree.connectComponents(nodes[r.parent_index()], nodes[r.child_index()])) {
        return {StatusCode::FAILED_PRECONDITION, "Nodes already belong to the same component"};
      }
      writeState(out, tree, r.version().tree_id());
      return Status::OK;
    });
  });
}

Status ZRpcTraceService::TraceDuplicate(grpc::ServerContext* context,
                                        const rpc::TraceDuplicateRequest* req,
                                        rpc::TraceState* reply)
{
  CHECK(req);
  return onUi(uiDispatcher(), context, reply, [version = req->version()](ZMainWindow& w, rpc::TraceState& out) {
    return withTree(*w.doc(), version, [&](ZSwcPack& original, TraceSession& session) {
      auto& trees = w.doc()->swcDoc();
      // Clear GUI selection before insertion. Creating selected graphics items
      // can otherwise change the source selection through the shared 2D scene.
      ZSwc snapshot = original.swc();
      for (auto& node : snapshot) {
        node.selected = false;
      }
      const auto id = trees.addUnsavedTrace(std::move(snapshot));
      w.doc()->setObjVisible(id, false);
      auto& copy = trees.swcPack(id);
      auto& separate = TraceSession::get(copy);
      separate.source = session.source;
      separate.image = session.image;
      if (auto* view = w.get3DWindow(); view && view->engine()) {
        initializeTracedSwcView(*view->engine(), version.tree_id(), id, trees.typeName());
      }
      writeState(out, copy, id);
      return Status::OK;
    });
  });
}

Status ZRpcTraceService::TraceCopyBranch(grpc::ServerContext* context,
                                         const rpc::TraceCopyBranchRequest* req,
                                         rpc::TraceState* reply)
{
  CHECK(req);
  if (!req->has_parent_index() || !req->has_root_index() || !req->has_donor_version()) {
    return {StatusCode::INVALID_ARGUMENT, "Specify the donor revision, subtree root and destination parent"};
  }
  return onUi(uiDispatcher(), context, reply, [r = *req](ZMainWindow& w, rpc::TraceState& out) {
    return editTree(*w.doc(), r.version(), [&](ZSwcPack& tree, TraceSession& target) {
      return withTree(*w.doc(), r.donor_version(), [&](ZSwcPack& donor, TraceSession& from) -> Status {
        if (&tree == &donor) {
          return {StatusCode::INVALID_ARGUMENT, "Copy from a different SWC"};
        }
        if (target.source && from.source &&
            (!sameSource(*target.source, *from.source) || target.image.expired() ||
             target.image.lock() != from.image.lock())) {
          return {StatusCode::FAILED_PRECONDITION, "Different tracing sources"};
        }
        if (r.parent_index() >= tree.decomposedNodes().size() || r.root_index() >= donor.decomposedNodes().size()) {
          return {StatusCode::OUT_OF_RANGE, "Invalid parent or subtree index"};
        }
        const auto root = donor.decomposedNodes()[r.root_index()];
        if (auto image = target.image.lock(); image && !from.source) {
          const auto info = image->imgInfo();
          for (auto it = donor.swc().begin(root); it != donor.swc().end(root); ++it) {
            if (!insideImage(info, {it->x, it->y, it->z}) || !validRadius(info, it->radius)) {
              return {StatusCode::INVALID_ARGUMENT, "Branch outside the destination image or invalid radius"};
            }
          }
        }
        tree.copyBranch(tree.decomposedNodes()[r.parent_index()], donor.swc(), root);
        writeState(out, tree, r.version().tree_id());
        return Status::OK;
      });
    });
  });
}

Status ZRpcTraceService::TraceAppendNodes(grpc::ServerContext* context,
                                          const rpc::TraceAppendNodesRequest* req,
                                          rpc::TraceState* reply)
{
  CHECK(req);
  if (req->nodes().empty()) {
    return {StatusCode::INVALID_ARGUMENT, "Specify at least one new node"};
  }
  return onUi(uiDispatcher(), context, reply, [r = *req](ZMainWindow& w, rpc::TraceState& out) {
    return editTree(*w.doc(), r.version(), [&](ZSwcPack& tree, TraceSession& session) -> Status {
      const auto image = session.image.lock();
      if (session.source && !image) {
        return {StatusCode::FAILED_PRECONDITION, "Tracing image is no longer available"};
      }
      const size_t count = tree.decomposedNodes().size();
      const auto info = image ? std::optional(image->imgInfo()) : std::nullopt;
      std::vector<std::pair<size_t, SwcNode>> additions;
      additions.reserve(r.nodes_size());
      for (const auto& n : r.nodes()) {
        if (n.has_parent_index() == n.has_batch_parent_index()) {
          return {StatusCode::INVALID_ARGUMENT, "Specify exactly one existing or batch parent"};
        }
        // Every path through new parents must terminate at an existing node.
        if ((n.has_parent_index() && n.parent_index() >= count) ||
            (n.has_batch_parent_index() && n.batch_parent_index() >= additions.size())) {
          return {StatusCode::OUT_OF_RANGE, "Parent must be an existing node or an earlier batch node"};
        }
        const auto pos = xyz(n.position());
        if (!n.has_position() || !n.has_radius() || !validEditGeometry(pos, n.radius(), info)) {
          return {StatusCode::INVALID_ARGUMENT, "Invalid SWC position or radius"};
        }
        if (n.type() < 0 || n.type() > std::numeric_limits<int>::max()) {
          return {StatusCode::INVALID_ARGUMENT, "SWC type outside the editor range"};
        }
        const size_t parent = n.has_parent_index() ? n.parent_index() : count + n.batch_parent_index();
        additions.emplace_back(parent, SwcNode(0, n.type(), pos.x, pos.y, pos.z, n.radius()));
      }
      tree.appendNodes(additions);
      writeState(out, tree, r.version().tree_id());
      return Status::OK;
    });
  });
}

Status ZRpcTraceService::TraceUpdateNodes(grpc::ServerContext* context,
                                          const rpc::TraceUpdateNodesRequest* req,
                                          rpc::TraceState* reply)
{
  CHECK(req);
  if (req->updates().empty()) {
    return {StatusCode::INVALID_ARGUMENT, "Specify at least one node update"};
  }
  return onUi(uiDispatcher(), context, reply, [r = *req](ZMainWindow& w, rpc::TraceState& out) {
    return editTree(*w.doc(), r.version(), [&](ZSwcPack& tree, TraceSession& session) -> Status {
      const auto& nodes = tree.decomposedNodes();
      std::unordered_set<size_t> seen;
      std::vector<std::pair<ZSwc::SwcTreeNode, SwcNode>> changes;
      const auto image = session.image.lock();
      const auto info = image ? std::optional(image->imgInfo()) : std::nullopt;
      // Resolve and validate every field before changing any live node.
      for (const auto& u : r.updates()) {
        if (!u.has_index() || !(u.has_type() || u.has_position() || u.has_radius())) {
          return {StatusCode::INVALID_ARGUMENT, "Specify a node index and at least one field"};
        }
        if (u.index() >= nodes.size()) {
          return {StatusCode::OUT_OF_RANGE, "Invalid node index"};
        }
        if (!seen.insert(u.index()).second) {
          return {StatusCode::INVALID_ARGUMENT, "Duplicate node update"};
        }
        const auto n = nodes[u.index()];
        auto& value = changes.emplace_back(n, *n).second;
        if (u.has_type()) {
          if (u.type() < 0 || u.type() > std::numeric_limits<int>::max()) {
            return {StatusCode::INVALID_ARGUMENT, "SWC type outside the editor range"};
          }
          value.type = u.type();
        }
        if (u.has_position()) {
          value.x = u.position().x();
          value.y = u.position().y();
          value.z = u.position().z();
        }
        if (u.has_radius()) {
          value.radius = u.radius();
        }
        if ((u.has_position() || u.has_radius()) &&
            !validEditGeometry({value.x, value.y, value.z}, value.radius, info, u.has_position())) {
          return {StatusCode::INVALID_ARGUMENT, "Invalid SWC position or radius"};
        }
      }
      tree.updateNodes(changes, QStringLiteral("Edit SWC nodes"));
      writeState(out, tree, r.version().tree_id());
      return Status::OK;
    });
  });
}

namespace {

enum class NodeAction
{
  Detach,
  Delete
};

Status editNodes(ZRpcUiDispatcher* dispatcher,
                 grpc::ServerContext* context,
                 const rpc::TraceNodeIndicesRequest* req,
                 rpc::TraceState* reply,
                 NodeAction action)
{
  CHECK(req);
  if (req->indices().empty()) {
    return {StatusCode::INVALID_ARGUMENT, "Specify at least one node"};
  }
  return onUi(dispatcher, context, reply, [r = *req, action](ZMainWindow& w, rpc::TraceState& out) {
    return editTree(*w.doc(), r.version(), [&](ZSwcPack& tree, TraceSession&) -> Status {
      const auto& nodes = tree.decomposedNodes();
      std::set<ZSwc::SwcTreeNode> targets;
      for (auto index : r.indices()) {
        if (index >= nodes.size()) {
          return {StatusCode::OUT_OF_RANGE, "Invalid node index"};
        }
        if (!targets.insert(nodes[index]).second) {
          return {StatusCode::INVALID_ARGUMENT, "Duplicate node index"};
        }
        if (action == NodeAction::Detach && ZSwc::isRoot(nodes[index])) {
          return {StatusCode::FAILED_PRECONDITION, "A root has no incoming edge"};
        }
      }
      if (action == NodeAction::Detach) {
        std::vector<ZSwc::SwcTreeNode> children;
        for (auto index : r.indices()) {
          children.push_back(nodes[index]);
        }
        tree.detachNodes(children);
      } else {
        tree.deleteNodes(targets);
      }
      writeState(out, tree, r.version().tree_id());
      return Status::OK;
    });
  });
}

} // namespace

Status ZRpcTraceService::TraceDetach(grpc::ServerContext* context,
                                     const rpc::TraceNodeIndicesRequest* req,
                                     rpc::TraceState* reply)
{
  return editNodes(uiDispatcher(), context, req, reply, NodeAction::Detach);
}

Status ZRpcTraceService::TraceDelete(grpc::ServerContext* context,
                                     const rpc::TraceNodeIndicesRequest* req,
                                     rpc::TraceState* reply)
{
  return editNodes(uiDispatcher(), context, req, reply, NodeAction::Delete);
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

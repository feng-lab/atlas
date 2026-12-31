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

} // namespace

Status
ZRpcTraceService::TraceProbe(grpc::ServerContext* context, const rpc::TraceProbeRequest* req, rpc::TracePeaks* reply)
{
  CHECK(req);
  CHECK(reply);
  if (!req->has_start() || !req->has_end() || !std::isfinite(req->threshold())) {
    return {StatusCode::INVALID_ARGUMENT, "Expected a probe segment and finite threshold"};
  }
  struct Probe
  {
    std::shared_ptr<const ZImgPack::VoxelSource> read;
    std::unique_ptr<ZImgPackVoxelVolume> volume;
  };
  Probe job;
  auto status = onUi(uiDispatcher(), context, &job, [source = req->source()](ZMainWindow& w, Probe& out) {
    std::shared_ptr<const ZImgPack> image;
    auto valid = sourceImage(*w.doc(), source, image);
    if (valid.ok()) {
      out.read = image->acquireVoxelRead();
      out.volume = std::make_unique<ZImgPackVoxelVolume>(image, source.channel(), source.time());
    }
    return valid;
  });
  if (!status.ok()) {
    return status;
  }
  try {
    for (const auto& peak : traceProbePeaks(*job.volume, xyz(req->start()), xyz(req->end()), req->threshold())) {
      auto* out = reply->add_peaks();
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
    return editTree(*w.doc(), r.version(), [&](ZSwcPack& tree, TraceSession& session) -> Status {
      if (!session.pending || session.pending->id != r.proposal_id()) {
        return {StatusCode::ABORTED, "Unknown or superseded branch proposal"};
      }
      auto& images = w.doc()->imgDoc();
      const auto id = session.pending->source.image_id();
      if (!images.hasObjWithID(id) || images.imgPackShared(id)->acquireVoxelRead() != session.pending->image.lock()) {
        return {StatusCode::ABORTED, "Source image changed"};
      }
      auto proposal = std::move(*session.pending);
      session.pending.reset();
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

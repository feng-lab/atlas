#pragma once

#include "scene.grpc.pb.h"

namespace nim {

class ZRpcUiDispatcher;

// Tracing methods of the existing Scene service. All document access is
// dispatched to the UI thread. The RPC worker runs voxel reads and fitting.
class ZRpcTraceService : public atlas::rpc::Scene::Service
{
protected:
  explicit ZRpcTraceService(ZRpcUiDispatcher* dispatcher)
    : m_uiDispatcher(dispatcher)
  {}

  [[nodiscard]] ZRpcUiDispatcher* uiDispatcher() const
  {
    return m_uiDispatcher;
  }

private:
  grpc::Status
  TraceAppendNodes(grpc::ServerContext*, const atlas::rpc::TraceAppendNodesRequest*, atlas::rpc::TraceState*) override;
  grpc::Status
  TraceCopyBranch(grpc::ServerContext*, const atlas::rpc::TraceCopyBranchRequest*, atlas::rpc::TraceState*) override;
  grpc::Status
  TraceCapture(grpc::ServerContext*, const atlas::rpc::TraceCaptureRequest*, atlas::rpc::TraceFrame*) override;
  grpc::Status TracePick(grpc::ServerContext*, const atlas::rpc::TracePickRequest*, atlas::rpc::TracePeaks*) override;
  grpc::Status
  TraceInspect(grpc::ServerContext*, const atlas::rpc::TraceInspectRequest*, atlas::rpc::TraceInspection*) override;
  grpc::Status
  TraceInspectLayers(grpc::ServerContext*,
                     grpc::ServerReaderWriter<atlas::rpc::TraceLayerChunk, atlas::rpc::TraceLayerRequest>*) override;
  grpc::Status TraceVoxels(grpc::ServerContext*,
                           const atlas::rpc::TraceVoxelsRequest*,
                           grpc::ServerWriter<atlas::rpc::TraceVoxelChunk>*) override;
  grpc::Status TraceProbe(grpc::ServerContext*, const atlas::rpc::TraceProbeRequest*, atlas::rpc::TracePeaks*) override;
  grpc::Status
  TraceCreate(grpc::ServerContext*, const atlas::rpc::TraceCreateRequest*, atlas::rpc::TraceState*) override;
  grpc::Status TraceGet(grpc::ServerContext*, const atlas::rpc::TraceGetRequest*, atlas::rpc::TraceTree*) override;
  grpc::Status TraceSeedPreview(grpc::ServerContext*,
                                const atlas::rpc::TraceSeedPreviewRequest*,
                                atlas::rpc::TraceSeedBatch*) override;
  grpc::Status
  TracePreview(grpc::ServerContext*, const atlas::rpc::TracePreviewRequest*, atlas::rpc::TraceProposal*) override;
  grpc::Status
  TraceCommit(grpc::ServerContext*, const atlas::rpc::TraceCommitRequest*, atlas::rpc::TraceState*) override;
  grpc::Status
  TraceReroot(grpc::ServerContext*, const atlas::rpc::TraceRerootRequest*, atlas::rpc::TraceState*) override;
  grpc::Status
  TraceConnect(grpc::ServerContext*, const atlas::rpc::TraceConnectRequest*, atlas::rpc::TraceState*) override;
  grpc::Status TraceEvaluateSeeds(grpc::ServerContext*,
                                  const atlas::rpc::TraceSeedPreviewRequest*,
                                  atlas::rpc::TraceSeedBatch*) override;
  grpc::Status
  TraceEvaluate(grpc::ServerContext*, const atlas::rpc::TracePreviewRequest*, atlas::rpc::TraceProposal*) override;
  grpc::Status
  TraceDuplicate(grpc::ServerContext*, const atlas::rpc::TraceDuplicateRequest*, atlas::rpc::TraceState*) override;
  grpc::Status
  TraceUpdateNodes(grpc::ServerContext*, const atlas::rpc::TraceUpdateNodesRequest*, atlas::rpc::TraceState*) override;
  grpc::Status
  TraceDetach(grpc::ServerContext*, const atlas::rpc::TraceNodeIndicesRequest*, atlas::rpc::TraceState*) override;
  grpc::Status
  TraceDelete(grpc::ServerContext*, const atlas::rpc::TraceNodeIndicesRequest*, atlas::rpc::TraceState*) override;
  grpc::Status
  TraceHistory(grpc::ServerContext*, const atlas::rpc::TraceHistoryRequest*, atlas::rpc::TraceState*) override;

  ZRpcUiDispatcher* m_uiDispatcher; // non-owning, outlives the server
};

} // namespace nim

#include "zvulkanblockidpipelines.h"

#include "z3drenderervulkanbackend.h"
#include "zlog.h"
#include "zvulkancontext.h"
#include "zvulkanpushconstants.h"
#include "zvulkanshader.h"

#include <array>

namespace nim {

void ZVulkanBlockIdPipelines::prepare(Z3DRendererVulkanBackend& backend,
                                      VulkanBlockIdCompactionMethod method,
                                      vk::Format inputFormat)
{
  CHECK(!backend.isRecording());
  auto& device = backend.device().context().device();
  const bool storage = blockIdCompactionMethodUsesStorage(method);
  auto& bindings = storage ? m_storage : m_sampled;
  constexpr auto stage = vk::ShaderStageFlagBits::eCompute;
  if (!*bindings.pipeline) {
    const std::array entries{
      vk::DescriptorSetLayoutBinding{.binding = 0,
                                     .descriptorType = vk::DescriptorType::eStorageBuffer,
                                     .descriptorCount = 1,
                                     .stageFlags = stage},
      vk::DescriptorSetLayoutBinding{.binding = 1,
                                     .descriptorType = vk::DescriptorType::eStorageImage,
                                     .descriptorCount = 1,
                                     .stageFlags = stage}
    };
    bindings.descriptors = vk::raii::DescriptorSetLayout(
      device,
      vk::DescriptorSetLayoutCreateInfo{.bindingCount = storage ? 2u : 1u, .pBindings = entries.data()});
    const std::array sets{backend.bindlessSampledImageDescriptorSetLayout(), *bindings.descriptors};
    CHECK(sets.front());
    // Storage append and emit use shorter prefixes of the same push range.
    const vk::PushConstantRange push{.stageFlags = stage, .size = sizeof(BlockIdCompactionPushConstants)};
    bindings.pipeline =
      vk::raii::PipelineLayout(device,
                               vk::PipelineLayoutCreateInfo{.setLayoutCount = static_cast<uint32_t>(sets.size()),
                                                            .pSetLayouts = sets.data(),
                                                            .pushConstantRangeCount = 1,
                                                            .pPushConstantRanges = &push});
  }

  auto load = [&](const QString& shader) {
    const auto spirv = ZVulkanShader::readSPIRVFile(ZVulkanShader::spirvResourcePath(shader));
    const vk::raii::ShaderModule module(
      device,
      vk::ShaderModuleCreateInfo{.codeSize = spirv.size() * sizeof(uint32_t), .pCode = spirv.data()});
    const vk::PipelineShaderStageCreateInfo compute{.stage = stage, .module = *module, .pName = "main"};
    vk::raii::Pipeline pipeline(device,
                                backend.device().context().pipelineCache(),
                                vk::ComputePipelineCreateInfo{.stage = compute, .layout = *bindings.pipeline});
    backend.notifyPipelineCreated();
    VLOG(1) << "Block-ID compaction pipeline: " << shader.toStdString();
    return pipeline;
  };

  const bool unique = method == VulkanBlockIdCompactionMethod::AppendStorageParallelFlushGpuUnique;
  if (unique && !*m_emit) {
    m_emit = load(QStringLiteral("block_id_compact_append_gpu_unique_emit.comp.spv"));
  }
  if (inputFormat == vk::Format::eUndefined) {
    CHECK(unique) << "Direct discovery requires GPU-unique compaction";
    return;
  }
  const auto key = std::pair{method, inputFormat};
  if (!m_readers.contains(key)) {
    m_readers.emplace(key, load(blockIdCompactionShaderFile(method, inputFormat)));
  }
}

const ZVulkanBlockIdPipelines::Layout& ZVulkanBlockIdPipelines::layout(VulkanBlockIdCompactionMethod method) const
{
  const auto& result = blockIdCompactionMethodUsesStorage(method) ? m_storage : m_sampled;
  CHECK(*result.pipeline && *result.descriptors);
  return result;
}

const vk::raii::Pipeline& ZVulkanBlockIdPipelines::reader(VulkanBlockIdCompactionMethod method,
                                                          vk::Format inputFormat) const
{
  const auto it = m_readers.find({method, inputFormat});
  CHECK(it != m_readers.end()) << "Missing prepared block-ID image reader";
  return it->second;
}

const vk::raii::Pipeline& ZVulkanBlockIdPipelines::emitPipeline() const
{
  CHECK(*m_emit);
  return m_emit;
}

} // namespace nim

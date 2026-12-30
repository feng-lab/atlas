#include "z3dglobalparameters.h"

#include "zwidgetsgroup.h"
#include "z3dgpuinfo.h"
#include "z3dcameracontrolwidget.h"
#include "z3dscratchresourcepool.h"
#include "z3drendererbase.h"
#include <QThread>
#include <algorithm>
#include <utility>

namespace nim {

namespace {

const QString ddpLabel = QStringLiteral("Dual Depth Peeling");
const QString ppllLabel = QStringLiteral("Per-Pixel Fragment List (PPLL Exact)");

RendererSceneState::LightingState buildLightingState(const Z3DGlobalParameters& params)
{
  RendererSceneState::LightingState lighting;

  const auto configuredCount = params.lightCount.get();
  const auto maxCount = static_cast<int>(params.lightPositions.size());
  constexpr int kMaxLights = 5;
  const auto clampedCount = std::clamp(configuredCount, 1, std::min(maxCount, kMaxLights));
  lighting.lightCount = clampedCount;

  const auto fill = [clampedCount](auto& destination, const auto& sources) {
    destination.resize(static_cast<size_t>(clampedCount));
    for (int i = 0; i < clampedCount; ++i) {
      destination[static_cast<size_t>(i)] = sources[static_cast<size_t>(i)]->get();
    }
  };

  fill(lighting.positions, params.lightPositions);
  fill(lighting.ambient, params.lightAmbients);
  fill(lighting.diffuse, params.lightDiffuses);
  fill(lighting.specular, params.lightSpeculars);
  fill(lighting.attenuation, params.lightAttenuations);
  fill(lighting.spotCutoff, params.lightSpotCutoff);
  fill(lighting.spotExponent, params.lightSpotExponent);
  fill(lighting.spotDirection, params.lightSpotDirection);

  return lighting;
}

RendererSceneState buildSceneState(const Z3DGlobalParameters& params)
{
  RendererSceneState state;
  state.sceneAmbient = params.sceneAmbient.get();
  state.weightedBlendedDepthScale = params.weightedBlendedDepthScale.get();
  state.devicePixelRatio = params.devicePixelRatio.get();
  TransparencyMode transparency = static_cast<TransparencyMode>(params.transparencyMethod.associatedData());
  const RenderBackend backend = static_cast<RenderBackend>(params.renderBackend.associatedData());
  if (backend == RenderBackend::OpenGL && transparency == TransparencyMode::PerPixelFragmentList) {
    // PPLL is Vulkan-only; preserve the existing OpenGL parity fallback even
    // if a serialized or coalesced backend transition temporarily retains it.
    transparency = TransparencyMode::DualDepthPeeling;
  }
  state.transparency = transparency;
  state.geometryAAMode = static_cast<GeometryAAMode>(params.geometriesAAMode.associatedData());
  state.lighting = buildLightingState(params);

  state.fog.mode = static_cast<FogMode>(params.fogMode.associatedData());
  state.fog.topColor = params.fogTopColor.get();
  state.fog.bottomColor = params.fogBottomColor.get();
  if (params.renderingTile && state.fog.mode != FogMode::None && state.fog.topColor != state.fog.bottomColor) {
    // Both backends interpolate fog with attachment-local fragment Y. Sample
    // the full gradient at the expanded tile ends so guards and SSAA use the
    // same colors as the corresponding positions in a single large render.
    const auto bottom = state.fog.bottomColor;
    const auto top = state.fog.topColor;
    state.fog.bottomColor = glm::mix(bottom, top, static_cast<float>(params.renderingTile->normalizedBottom()));
    state.fog.topColor = glm::mix(bottom, top, static_cast<float>(params.renderingTile->normalizedTop()));
  }
  const glm::ivec2 fogRange = params.fogRange.get();
  state.fog.range = glm::vec2(fogRange);
  state.fog.density = params.fogDensity.get();

  return state;
}

} // namespace

void Z3DGlobalParameters::TransparencyParameter::readValue(const json::value& value)
{
  // Only the backend can register methods and assign their renderer enums.
  // The generic option reader would add an unavailable method with enum zero.
  select(json::value_to<QString>(value));
}

void Z3DGlobalParameters::TransparencyParameter::makeValid(QString& value) const
{
  // Both scene loading and animation playback should match a live backend switch.
  if (value == ppllLabel && !hasOption(ppllLabel)) {
    value = ddpLabel;
  }
  ZStringIntOptionParameter::makeValid(value);
}

Z3DGlobalParameters::Z3DGlobalParameters(Z3DScratchResourcePool& scratchPool, RenderBackend backend)
  : m_scratchPool(scratchPool)
  , renderBackend("Render Backend")
  , geometriesAAMode("Anti-Aliasing")
  , transparencyMethod("Transparency")
  , weightedBlendedDepthScale("Weighted Blended Depth Scale", 1.f, 1e-3f, 1e3f)
  , lightCount("Light Count", 5, 1, 5)
  , sceneAmbient("Scene Ambient", glm::vec4(0.2f, 0.2f, 0.2f, 1.f))
  , fogMode("Fog Mode")
  , fogTopColor("Fog Top Color", glm::vec3(.9f, .9f, .9f))
  , fogBottomColor("Fog Bottom Color", glm::vec3(.9f, .9f, .9f))
  , fogRange("Fog Range", glm::ivec2(100, 50000), 1, 1e5)
  , fogDensity("Fog Density", 1.f, 0.0001f, 10.f)
  , camera("Camera", Z3DCamera(backend))
  , pickingManager()
  , interactionHandler("Interaction Handler", &camera)
  , globalXCut("Global X Cut", glm::vec2(0, 0), 0, 0)
  , globalYCut("Global Y Cut", glm::vec2(0, 0), 0, 0)
  , globalZCut("Global Z Cut", glm::vec2(0, 0), 0, 0)
  , devicePixelRatio("Device Pixel Ratio", 1.f, 1.f, 16.f)
{
  CHECK(backend == RenderBackend::OpenGL || backend == RenderBackend::Vulkan)
    << "Z3DGlobalParameters constructed with invalid RenderBackend value";

  renderBackend.clearOptions();
  renderBackend.addOptionsWithData(
    std::make_pair(enumToQString(RenderBackend::OpenGL), static_cast<int>(RenderBackend::OpenGL)),
    std::make_pair(enumToQString(RenderBackend::Vulkan), static_cast<int>(RenderBackend::Vulkan)));
  renderBackend.select(enumToQString(backend));
  renderBackend.setDescription(QStringLiteral("Choose the renderer for this 3D view."));
  // addParameter(renderBackend);

  geometriesAAMode.addLegacyName(QStringLiteral("Multisample Anti-Aliasing"));
  geometriesAAMode.clearOptions();
  geometriesAAMode.addOptionsWithData(
    std::make_pair(QStringLiteral("None"), static_cast<int>(GeometryAAMode::None)),
    std::make_pair(QStringLiteral("2x2"), static_cast<int>(GeometryAAMode::Supersample2x2)));
  geometriesAAMode.select(QStringLiteral("2x2"));
  geometriesAAMode.setDescription(QStringLiteral(
    "Geometry supersampling for crisper edges. '2x2' improves quality at higher cost; 'None' is faster."));
  addParameter(geometriesAAMode);

  transparencyMethod.clearOptions();
  transparencyMethod.addOptionsWithData(
    std::make_pair(QStringLiteral("Blend Delayed"), static_cast<int>(TransparencyMode::BlendDelayed)),
    std::make_pair(QStringLiteral("Blend No Depth Mask"), static_cast<int>(TransparencyMode::BlendNoDepthMask)),
    std::make_pair(QStringLiteral("Weighted Average"), static_cast<int>(TransparencyMode::WeightedAverage)),
    std::make_pair(QStringLiteral("Weighted Blended"), static_cast<int>(TransparencyMode::WeightedBlended)),
    std::make_pair(ddpLabel, static_cast<int>(TransparencyMode::DualDepthPeeling)));
  transparencyMethod.select(QStringLiteral("Weighted Average"));
  transparencyMethod.setDescription(
    QStringLiteral("Transparency compositing method. Weighted Average (default) is fast and stable;"
                   " Weighted Blended reduces bleed-through with 'Weighted Blended Depth Scale';"
                   " Dual Depth Peeling is more accurate but heavier;"
                   " Per-Pixel Fragment List (PPLL) is exact OIT on Vulkan (falls back to DDP on OpenGL)."));
  // weightedBlendedDepthScale.setStyle("SPINBOX");

  //  if (Z3DGpuInfoInstance.isLinkedListSupported())
  //    m_transparencyMethod.addOption("Linked List");

  addParameter(transparencyMethod);

  // Vulkan-only option: expose exact OIT (PPLL) only when Vulkan is selected.
  updateTransparencyOptionsForBackend(backend);
  addParameter(weightedBlendedDepthScale);
  weightedBlendedDepthScale.setDescription(
    QStringLiteral("Tuning scalar for Weighted Blended transparency. Increase to reduce bleed-through;"
                   " affects only 'Weighted Blended' mode."));

  m_cameraParameterIndex = m_parameters.size();
  addParameter(camera);
  camera.setDescription(QStringLiteral(
    "3D camera bundle with fields: 'Eye Position Vec3', 'Center Position Vec3', 'Up Vector Vec3', 'Field of View Float', 'Projection Type StringIntOption'."));

  globalXCut.setSingleStep(1);
  globalYCut.setSingleStep(1);
  globalZCut.setSingleStep(1);
  addParameter(globalXCut);
  addParameter(globalYCut);
  addParameter(globalZCut);
  // Keep ZCutSpanParameter's own rich description (LLM + formulas). No override here.

  connect(&camera, &Z3DCameraParameter::valueChanged, this, &Z3DGlobalParameters::markGlobalViewStateDirty);
  connect(&sceneAmbient, &ZVec4Parameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&weightedBlendedDepthScale,
          &ZFloatParameter::valueChanged,
          this,
          &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&devicePixelRatio, &ZFloatParameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  // Global cut changes affect scene state
  connect(&globalXCut, &ZFloatSpanParameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&globalYCut, &ZFloatSpanParameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&globalZCut, &ZFloatSpanParameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&transparencyMethod,
          &ZStringIntOptionParameter::valueChanged,
          this,
          &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&geometriesAAMode,
          &ZStringIntOptionParameter::valueChanged,
          this,
          &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&lightCount, &ZIntParameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&fogMode, &ZStringIntOptionParameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&fogTopColor, &ZVec3Parameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&fogBottomColor, &ZVec3Parameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&fogRange, &ZIntSpanParameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&fogDensity, &ZFloatParameter::valueChanged, this, &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&renderBackend,
          &ZStringIntOptionParameter::valueChanged,
          this,
          &Z3DGlobalParameters::markGlobalSceneStateDirty);
  connect(&renderBackend, &ZStringIntOptionParameter::valueChanged, this, [this]() {
    updateTransparencyOptionsForBackend(static_cast<RenderBackend>(renderBackend.associatedData()));
  });

  // lights
  QString lightname = "Key Light";
  QString name = lightname + " Position";
  lightPositions.emplace_back(std::make_unique<ZVec4Parameter>(name,
                                                               glm::vec4(0.1116f, 0.7660f, 0.6330f, 0.0f),
                                                               glm::vec4(-1.0f),
                                                               glm::vec4(1.f)));
  name = lightname + " Ambient";
  lightAmbients.emplace_back(std::make_unique<ZVec4Parameter>(name, glm::vec4(0.1f, 0.1f, 0.1f, 1.0f)));
  name = lightname + " Diffuse";
  lightDiffuses.emplace_back(std::make_unique<ZVec4Parameter>(name, glm::vec4(0.75f, 0.75f, 0.75f, 1.0f)));
  name = lightname + " Specular";
  lightSpeculars.emplace_back(std::make_unique<ZVec4Parameter>(name, glm::vec4(0.85f, 0.85f, 0.85f, 1.0f)));
  name = lightname + " Attenuation";
  lightAttenuations.emplace_back(
    std::make_unique<ZVec3Parameter>(name, glm::vec3(1.f, 0.f, 0.f), glm::vec3(0.f), glm::vec3(100.f)));
  name = lightname + " Spot Cutoff";
  lightSpotCutoff.emplace_back(std::make_unique<ZFloatParameter>(name, 180.f, 0.f, 180.f));
  name = lightname + " Spot Exponent";
  lightSpotExponent.emplace_back(std::make_unique<ZFloatParameter>(name, 1.f, 0.f, 50.f));
  name = lightname + " Spot Direction";
  lightSpotDirection.emplace_back(
    std::make_unique<ZVec3Parameter>(name, glm::vec3(-0.1116f, -0.7660f, -0.6330f), glm::vec3(-1.f), glm::vec3(1.f)));

  lightname = "Head Light";
  name = lightname + " Position";
  lightPositions.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.f, 0.f, 1.f, 0.0f), glm::vec4(-1.0f), glm::vec4(1.f)));
  name = lightname + " Ambient";
  lightAmbients.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.1 * 0.333f, 0.1 * 0.333f, 0.1 * 0.333f, 1.0f)));
  name = lightname + " Diffuse";
  lightDiffuses.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.75 * 0.333f, 0.75 * 0.333f, 0.75 * 0.333f, 1.0f)));
  name = lightname + " Specular";
  lightSpeculars.emplace_back(std::make_unique<ZVec4Parameter>(name, glm::vec4(0.f, 0.f, 0.f, 1.0f)));
  name = lightname + " Attenuation";
  lightAttenuations.emplace_back(
    std::make_unique<ZVec3Parameter>(name, glm::vec3(1.f, 0.f, 0.f), glm::vec3(0.f), glm::vec3(100.f)));
  name = lightname + " Spot Cutoff";
  lightSpotCutoff.emplace_back(std::make_unique<ZFloatParameter>(name, 180.f, 0.f, 180.f));
  name = lightname + " Spot Exponent";
  lightSpotExponent.emplace_back(std::make_unique<ZFloatParameter>(name, 1.f, 0.f, 50.f));
  name = lightname + " Spot Direction";
  lightSpotDirection.emplace_back(
    std::make_unique<ZVec3Parameter>(name, glm::vec3(0.f, 0.f, -1.f), glm::vec3(-1.f), glm::vec3(1.f)));

  lightname = "Fill Light";
  name = lightname + " Position";
  lightPositions.emplace_back(std::make_unique<ZVec4Parameter>(name,
                                                               glm::vec4(-0.0449f, -0.9659f, 0.2549f, 0.0f),
                                                               glm::vec4(-1.0f),
                                                               glm::vec4(1.f)));
  name = lightname + " Ambient";
  lightAmbients.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.1 * 0.333f, 0.1 * 0.333f, 0.1 * 0.333f, 1.0f)));
  name = lightname + " Diffuse";
  lightDiffuses.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.75 * 0.333f, 0.75 * 0.333f, 0.75 * 0.333f, 1.0f)));
  name = lightname + " Specular";
  lightSpeculars.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.85 * 0.333f, 0.85 * 0.333f, 0.85 * 0.333f, 1.0f)));
  name = lightname + " Attenuation";
  lightAttenuations.emplace_back(
    std::make_unique<ZVec3Parameter>(name, glm::vec3(1.f, 0.f, 0.f), glm::vec3(0.f), glm::vec3(100.f)));
  name = lightname + " Spot Cutoff";
  lightSpotCutoff.emplace_back(std::make_unique<ZFloatParameter>(name, 180.f, 0.f, 180.f));
  name = lightname + " Spot Exponent";
  lightSpotExponent.emplace_back(std::make_unique<ZFloatParameter>(name, 1.f, 0.f, 50.f));
  name = lightname + " Spot Direction";
  lightSpotDirection.emplace_back(
    std::make_unique<ZVec3Parameter>(name, glm::vec3(0.0449f, 0.9659f, -0.2549f), glm::vec3(-1.f), glm::vec3(1.f)));

  lightname = "Back Light 1";
  name = lightname + " Position";
  lightPositions.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.9397f, 0.f, -0.3420f, 0.0f), glm::vec4(-1.0f), glm::vec4(1.f)));
  name = lightname + " Ambient";
  lightAmbients.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.1 * 0.27f, 0.1 * 0.27f, 0.1 * 0.27f, 1.0f)));
  name = lightname + " Diffuse";
  lightDiffuses.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.75 * 0.27f, 0.75 * 0.27f, 0.75 * 0.27f, 1.0f)));
  name = lightname + " Specular";
  lightSpeculars.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.85 * 0.27f, 0.85 * 0.27f, 0.85 * 0.27f, 1.0f)));
  name = lightname + " Attenuation";
  lightAttenuations.emplace_back(
    std::make_unique<ZVec3Parameter>(name, glm::vec3(1.f, 0.f, 0.f), glm::vec3(0.f), glm::vec3(100.f)));
  name = lightname + " Spot Cutoff";
  lightSpotCutoff.emplace_back(std::make_unique<ZFloatParameter>(name, 180.f, 0.f, 180.f));
  name = lightname + " Spot Exponent";
  lightSpotExponent.emplace_back(std::make_unique<ZFloatParameter>(name, 1.f, 0.f, 50.f));
  name = lightname + " Spot Direction";
  lightSpotDirection.emplace_back(
    std::make_unique<ZVec3Parameter>(name, glm::vec3(-0.9397f, 0.f, 0.3420f), glm::vec3(-1.f), glm::vec3(1.f)));

  lightname = "Back Light 2";
  name = lightname + " Position";
  lightPositions.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(-0.9397f, 0.f, -0.3420f, 0.0f), glm::vec4(-1.0f), glm::vec4(1.f)));
  name = lightname + " Ambient";
  lightAmbients.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.1 * 0.27f, 0.1 * 0.27f, 0.1 * 0.27f, 1.0f)));
  name = lightname + " Diffuse";
  lightDiffuses.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.75 * 0.27f, 0.75 * 0.27f, 0.75 * 0.27f, 1.0f)));
  name = lightname + " Specular";
  lightSpeculars.emplace_back(
    std::make_unique<ZVec4Parameter>(name, glm::vec4(0.85 * 0.27f, 0.85 * 0.27f, 0.85 * 0.27f, 1.0f)));
  name = lightname + " Attenuation";
  lightAttenuations.emplace_back(
    std::make_unique<ZVec3Parameter>(name, glm::vec3(1.f, 0.f, 0.f), glm::vec3(0.f), glm::vec3(100.f)));
  name = lightname + " Spot Cutoff";
  lightSpotCutoff.emplace_back(std::make_unique<ZFloatParameter>(name, 180.f, 0.f, 180.f));
  name = lightname + " Spot Exponent";
  lightSpotExponent.emplace_back(std::make_unique<ZFloatParameter>(name, 1.f, 0.f, 50.f));
  name = lightname + " Spot Direction";
  lightSpotDirection.emplace_back(
    std::make_unique<ZVec3Parameter>(name, glm::vec3(0.9397f, 0.f, 0.3420f), glm::vec3(-1.f), glm::vec3(1.f)));

  addParameter(lightCount);
  lightCount.setDescription(QStringLiteral("Number of active lights used for shading (1–5)."));

  for (size_t i = 0; i < lightPositions.size(); ++i) {
    lightAmbients[i]->setStyle("COLOR");
    lightDiffuses[i]->setStyle("COLOR");
    lightSpeculars[i]->setStyle("COLOR");
    addParameter(*lightPositions[i]);
    connect(lightPositions[i].get(),
            &ZVec4Parameter::valueChanged,
            this,
            &Z3DGlobalParameters::markGlobalSceneStateDirty);
    addParameter(*lightAmbients[i]);
    connect(lightAmbients[i].get(),
            &ZVec4Parameter::valueChanged,
            this,
            &Z3DGlobalParameters::markGlobalSceneStateDirty);
    addParameter(*lightDiffuses[i]);
    connect(lightDiffuses[i].get(),
            &ZVec4Parameter::valueChanged,
            this,
            &Z3DGlobalParameters::markGlobalSceneStateDirty);
    addParameter(*lightSpeculars[i]);
    connect(lightSpeculars[i].get(),
            &ZVec4Parameter::valueChanged,
            this,
            &Z3DGlobalParameters::markGlobalSceneStateDirty);
    addParameter(*lightAttenuations[i]);
    connect(lightAttenuations[i].get(),
            &ZVec3Parameter::valueChanged,
            this,
            &Z3DGlobalParameters::markGlobalSceneStateDirty);
    addParameter(*lightSpotCutoff[i]);
    connect(lightSpotCutoff[i].get(),
            &ZFloatParameter::valueChanged,
            this,
            &Z3DGlobalParameters::markGlobalSceneStateDirty);
    addParameter(*lightSpotExponent[i]);
    connect(lightSpotExponent[i].get(),
            &ZFloatParameter::valueChanged,
            this,
            &Z3DGlobalParameters::markGlobalSceneStateDirty);
    addParameter(*lightSpotDirection[i]);
    connect(lightSpotDirection[i].get(),
            &ZVec3Parameter::valueChanged,
            this,
            &Z3DGlobalParameters::markGlobalSceneStateDirty);
  }

  sceneAmbient.setStyle("COLOR");
  addParameter(sceneAmbient);
  sceneAmbient.setDescription(QStringLiteral("Ambient scene color applied globally."));

  // fog
  fogMode.clearOptions();
  fogMode.addOptionsWithData(
    std::make_pair(QStringLiteral("None"), static_cast<int>(FogMode::None)),
    std::make_pair(QStringLiteral("Linear"), static_cast<int>(FogMode::Linear)),
    std::make_pair(QStringLiteral("Exponential"), static_cast<int>(FogMode::Exponential)),
    std::make_pair(QStringLiteral("Squared Exponential"), static_cast<int>(FogMode::ExponentialSquared)));
  fogMode.select(QStringLiteral("None"));
  fogMode.setDescription(
    QStringLiteral("Fade lit geometry toward the fog colors with distance. The orientation axis stays clear."));
  addParameter(fogMode);
  fogTopColor.setStyle("COLOR");
  fogBottomColor.setStyle("COLOR");
  fogRange.setSingleStep(1);
  fogDensity.setSingleStep(0.00001);
  fogDensity.setDecimal(5);
  addParameter(fogTopColor);
  addParameter(fogBottomColor);
  addParameter(fogRange);
  addParameter(fogDensity);
  fogTopColor.setDescription(QStringLiteral("Top color of vertical fog gradient (when fog is enabled)."));
  fogBottomColor.setDescription(QStringLiteral("Bottom color of vertical fog gradient (when fog is enabled)."));
  fogRange.setDescription(QStringLiteral("Near/Far depth range where fog is applied."));
  fogDensity.setDescription(QStringLiteral("Fog density factor (used by exponential modes)."));

  markGlobalSceneStateDirty();
  markGlobalViewStateDirty();

  devicePixelRatio.setEnabled(false);
  devicePixelRatio.setDescription(
    QStringLiteral("Detected display scale (read-only); used to auto-tune anti-aliasing."));

  pickingManager.setDevicePixelRatio(devicePixelRatio.get());
}

void Z3DGlobalParameters::ensureRendererState()
{
  const bool tileChanged = m_rendererViewState.tile != renderingTile;
  if (m_rendererSceneStateDirty || m_rendererViewStateDirty || tileChanged) {
    pickingManager.invalidatePicking();
  }
  if (m_rendererSceneStateDirty || (tileChanged && m_rendererSceneState.fog.mode != FogMode::None)) {
    m_rendererSceneState = buildSceneState(*this);
    m_rendererSceneStateDirty = false;
  }
  if (m_rendererViewStateDirty || tileChanged) {
    m_rendererViewState = Z3DRendererBase::buildViewStateFromCamera(camera.get(), renderingTile);
    m_rendererViewStateDirty = false;
  }
}

void Z3DGlobalParameters::updateTransparencyOptionsForBackend(RenderBackend backend, bool preferPpll)
{
  CHECK(backend == RenderBackend::OpenGL || backend == RenderBackend::Vulkan)
    << "Cannot update transparency options for an invalid render backend";
  const bool hasPPLL = transparencyMethod.hasOption(ppllLabel);

  if (backend == RenderBackend::Vulkan) {
    const bool enteringVulkan = !hasPPLL;
    if (enteringVulkan) {
      transparencyMethod.addOptionWithData(
        std::make_pair(ppllLabel, static_cast<int>(TransparencyMode::PerPixelFragmentList)));
    }
    // Vulkan DDP currently has a CPU readback cost, so preserve the existing
    // OpenGL->Vulkan default to PPLL. Users can still select DDP afterwards.
    if (enteringVulkan && preferPpll && transparencyMethod.isSelected(ddpLabel)) {
      transparencyMethod.select(ppllLabel);
    }
    return;
  }

  if (hasPPLL) {
    // On a failed OpenGL switch, distinguish a user's DDP choice from the temporary fallback.
    m_wasUsingPpll = transparencyMethod.isSelected(ppllLabel);
    if (m_wasUsingPpll) {
      transparencyMethod.select(ddpLabel);
    }
    transparencyMethod.removeOption(ppllLabel);
  }
}

void Z3DGlobalParameters::restoreBackendAfterFailedInitialization(RenderBackend activeBackend)
{
  CHECK(QThread::currentThread() == thread()) << "Render backend recovery must run on the parameters owner thread";
  CHECK_NE(renderBackend.associatedData(), static_cast<int>(activeBackend));
  CHECK(camera.get().getBackend() == activeBackend);

  // applyBackendSwitch() can run synchronously from renderBackend.valueChanged,
  // while the normal parameter setter is deliberately non-reentrant.
  renderBackend.restoreSelectionWithoutValueChanged(enumToQString(activeBackend));
  updateTransparencyOptionsForBackend(activeBackend, m_wasUsingPpll);
  markGlobalSceneStateDirty();

  CHECK_EQ(renderBackend.associatedData(), static_cast<int>(activeBackend));
}

void Z3DGlobalParameters::setDevicePixelRatio(float f)
{
  if (f != devicePixelRatio.get()) {
    devicePixelRatio.set(f);
    pickingManager.setDevicePixelRatio(f);
    // Auto-tune geometry anti-aliasing mode based on display DPI.
    // - On high-DPI (Retina) screens (DPR >= 2), disable 2x2 supersample to avoid redundant cost.
    // - On standard-DPI screens (DPR < 2), prefer 2x2 supersample for crisper edges when enabled.
    const auto current = static_cast<GeometryAAMode>(geometriesAAMode.associatedData());
    if (f >= 2.0f) {
      if (current != GeometryAAMode::None) {
        geometriesAAMode.select(QStringLiteral("None"));
      }
    } else { // f < 2.0f
      if (current == GeometryAAMode::None) {
        geometriesAAMode.select(QStringLiteral("2x2"));
      }
    }
  }
}

folly::CancellationToken Z3DGlobalParameters::currentMeshLodViewCancellationToken() const
{
  const std::scoped_lock lock(m_meshLodViewCancellationMutex);
  CHECK(m_meshLodViewCancellationSource);
  return m_meshLodViewCancellationSource->getToken();
}

void Z3DGlobalParameters::requestMeshLodViewCancellation()
{
  std::shared_ptr<folly::CancellationSource> source;
  {
    const std::scoped_lock lock(m_meshLodViewCancellationMutex);
    CHECK(m_meshLodViewCancellationSource);
    source = m_meshLodViewCancellationSource;
    m_meshLodViewCancellationSource = std::make_shared<folly::CancellationSource>();
  }
  CHECK(source);
  source->requestCancellation();
}

void Z3DGlobalParameters::read(const json::object& json)
{
  for (auto& m_parameter : m_parameters) {
    m_parameter->read(json);
  }
}

void Z3DGlobalParameters::write(json::object& json) const
{
  for (auto m_parameter : m_parameters) {
    m_parameter->write(json);
  }
}

std::shared_ptr<ZWidgetsGroup> Z3DGlobalParameters::widgetsGroup(bool includeCamera, Z3DRenderingEngine& engine)
{
  if (!m_widgetsGrp) {
    m_widgetsGrp = std::make_shared<ZWidgetsGroup>("Global", 1);
    m_widgetsGrpNoCamera = std::make_shared<ZWidgetsGroup>("Lighting", 1);

    m_widgetsGrp->addChild(renderBackend, 1);
    m_widgetsGrpNoCamera->addChild(renderBackend, 1);

    for (size_t i = 0; i < m_parameters.size(); ++i) {
      if (i == m_cameraParameterIndex) {
        m_widgetsGrp->addChild(*(new Z3DCameraControlWidget(engine)), 1);
        m_widgetsGrp->addChild(*m_parameters[i], 1);
      } else {
        m_widgetsGrp->addChild(*m_parameters[i], 1);
        m_widgetsGrpNoCamera->addChild(*m_parameters[i], 1);
      }
    }

    m_widgetsGrp->addChild(devicePixelRatio, 1);
    m_widgetsGrpNoCamera->addChild(devicePixelRatio, 1);
  }
  return includeCamera ? m_widgetsGrp : m_widgetsGrpNoCamera;
}

void Z3DGlobalParameters::cameraFocusesOn(double x, double y, double z, double radius)
{
  ZBBox<glm::dvec3> bound(glm::dvec3(x, y, z) - radius, glm::dvec3(x, y, z) + radius);
  camera.resetCamera(bound, Z3DCamera::ResetOption::ResetAll);
}

void Z3DGlobalParameters::cameraFocusesOn(const ZBBox<glm::dvec3>& bound, double minRadius)
{
  if (bound.empty()) {
    return;
  }
  glm::dvec3 cent = (bound.minCorner + bound.maxCorner) / 2.;
  auto bd = bound;
  bd.expand(ZBBox<glm::dvec3>(cent - minRadius, cent + minRadius));
  camera.resetCamera(bd, Z3DCamera::ResetOption::PreserveViewVector);
}

void Z3DGlobalParameters::cameraPointsTo(double x, double y, double z)
{
  camera.setCenter(glm::vec3(x, y, z));
}

void Z3DGlobalParameters::cameraPointsTo(const ZBBox<glm::dvec3>& bound)
{
  if (bound.empty()) {
    return;
  }
  auto cent = glm::vec3((bound.minCorner + bound.maxCorner) / 2.);
  camera.setCenter(cent);
}

void Z3DGlobalParameters::applyBoundsForCuts(const ZBBox<glm::dvec3>& bound)
{
  // Compute new axis-aligned ranges with small padding
  const auto nx = std::floor(bound.minCorner.x) - 1.0;
  const auto xx = std::ceil(bound.maxCorner.x) + 1.0;
  const auto ny = std::floor(bound.minCorner.y) - 1.0;
  const auto xy = std::ceil(bound.maxCorner.y) + 1.0;
  const auto nz = std::floor(bound.minCorner.z) - 1.0;
  const auto xz = std::ceil(bound.maxCorner.z) + 1.0;
  globalXCut.applyBounds(nx, xx);
  globalYCut.applyBounds(ny, xy);
  globalZCut.applyBounds(nz, xz);
}

} // namespace nim

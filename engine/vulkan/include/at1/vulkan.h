#pragma once

// TurboKurwaTwinEngine's Vulkan interface. The host owns the opaque objects. Only the
// renderer records commands, accesses VkDevice and retires GPU allocations.
// The numeric constants below are the Vulkan values used by the engine.
// Clients need no Vulkan SDK. Rust checks the native record layouts against ash.
#include <stddef.h>
#include <stdint.h>

using At1VkBool = uint32_t;
using At1VkSubmissionIndex = uint64_t;
using At1VkInstanceFlag = uint64_t;
using At1VkBufferUsage = uint32_t;
using At1VkTextureUsage = uint32_t;
using At1VkShaderStage = uint32_t;
using At1VkColorWriteMask = uint32_t;

struct At1VkText {
    const char *data{};
    size_t length{};
};
constexpr At1VkText at1VkText(const char *text) {
    size_t n = 0;
    if (text) while (text[n]) ++n;
    return {text, n};
}

using At1VkInstance = struct At1VkInstanceImpl *;
using At1VkSurface = struct At1VkSurfaceImpl *;
using At1VkDevice = struct At1VkDeviceImpl *;
using At1VkPipelineLayout = struct At1VkPipelineLayoutImpl *;
using At1VkDescriptorSetLayout = struct At1VkDescriptorSetLayoutImpl *;
using At1VkDescriptorSet = struct At1VkDescriptorSetImpl *;
using At1VkBuffer = struct At1VkBufferImpl *;
using At1VkTexture = struct At1VkTextureImpl *;
using At1VkSampler = struct At1VkSamplerImpl *;
using At1VkShaderModule = struct At1VkShaderModuleImpl *;
using At1VkComputePipeline = struct At1VkComputePipelineImpl *;
using At1VkRenderPipeline = struct At1VkRenderPipelineImpl *;
using At1VkEncoder = struct At1VkEncoderImpl *;
using At1VkCommandBuffer = struct At1VkCommandBufferImpl *;
using At1VkRenderPass = struct At1VkRenderPassImpl *;
using At1VkUploadStream = struct At1VkUploadStreamImpl *;
using At1VkUploadReceipt = struct At1VkUploadReceiptImpl *;

// Device selection, diagnostics and presentation.
enum At1VkDevicePreference : uint32_t {
    At1VkDevicePreference_HighPerformance, At1VkDevicePreference_LowPower, At1VkDevicePreference_Software
};
enum At1VkDeviceType : uint32_t {
    At1VkDeviceType_Unknown = 0, At1VkDeviceType_IntegratedGPU = 1,
    At1VkDeviceType_DiscreteGPU = 2, At1VkDeviceType_VirtualGPU = 3, At1VkDeviceType_CPU = 4
};
enum At1VkFeatureName : uint32_t {
    At1VkFeatureName_TextureCompressionBC = 1, At1VkFeatureName_DualSourceBlending,
    At1VkFeatureName_PrimitiveIndex, At1VkFeatureName_IndirectFirstInstance,
    At1VkFeatureName_MultiDrawIndirectCount, At1VkFeatureName_DynamicColorState,
    At1VkFeatureName_OrderedColorAttachmentRead, At1VkFeatureName_IndependentBlend,
    At1VkFeatureName_ExactEffectProjection, At1VkFeatureName_SamplerAnisotropy
};
enum At1VkLogLevel : uint32_t {
    At1VkLogLevel_Off, At1VkLogLevel_Error, At1VkLogLevel_Warn,
    At1VkLogLevel_Info, At1VkLogLevel_Debug, At1VkLogLevel_Trace
};
enum At1VkErrorType : uint32_t {
    At1VkErrorType_Validation = 1, At1VkErrorType_OutOfMemory, At1VkErrorType_Internal
};
enum At1VkStatus : uint32_t {
    At1VkStatus_Error, At1VkStatus_Success, At1VkStatus_Outdated, At1VkStatus_SurfaceLost
};
enum At1VkSubmissionStatus : uint32_t { At1VkSubmissionStatus_Error, At1VkSubmissionStatus_Success };
enum At1VkAcquireResult : uint32_t {
    At1VkAcquireResult_Error, At1VkAcquireResult_Ready, At1VkAcquireResult_Suboptimal,
    At1VkAcquireResult_Timeout, At1VkAcquireResult_Outdated, At1VkAcquireResult_Lost, At1VkAcquireResult_Occluded
};
enum At1VkNativeSurfaceKind : uint32_t {
    At1VkNativeSurfaceKind_Win32 = 1, At1VkNativeSurfaceKind_Xlib, At1VkNativeSurfaceKind_Wayland
};
enum At1VkPresentMode : uint32_t {
    At1VkPresentMode_Immediate, At1VkPresentMode_Mailbox, At1VkPresentMode_Fifo, At1VkPresentMode_FifoRelaxed,
    At1VkPresentMode_Undefined = 0x7fffffff
};
enum At1VkCompositeAlphaMode : uint32_t {
    At1VkCompositeAlphaMode_Auto = 0, At1VkCompositeAlphaMode_Opaque = 1,
    At1VkCompositeAlphaMode_Premultiplied = 2, At1VkCompositeAlphaMode_Unpremultiplied = 4,
    At1VkCompositeAlphaMode_Inherit = 8
};
static const At1VkInstanceFlag At1VkInstanceFlag_Debug = 1, At1VkInstanceFlag_Validation = 2;
using At1VkLogCallback = void (*)(At1VkLogLevel, At1VkText, void *);
using At1VkDeviceLostCallback = void (*)(At1VkDevice, At1VkText, void *);
using At1VkUncapturedErrorCallback = void (*)(At1VkDevice, At1VkErrorType, At1VkText, void *);
using At1VkSubmissionCallback = void (*)(At1VkSubmissionStatus, At1VkText, void *);
using At1VkSubmissionAdmissionCallback = void (*)(At1VkSubmissionIndex, void *);
struct At1VkSubmissionCallbackInfo { At1VkSubmissionCallback callback{}; void *context{}; };
struct At1VkDeviceLostCallbackInfo { At1VkDeviceLostCallback callback{}; void *context{}; };
struct At1VkUncapturedErrorCallbackInfo { At1VkUncapturedErrorCallback callback{}; void *context{}; };
struct At1VkInstanceDescriptor { At1VkInstanceFlag flags{}; };
struct At1VkSurfaceDescriptor {
    At1VkNativeSurfaceKind kind{};
    void *display{};
    void *surface{};
    uint64_t window{};
};
struct At1VkDeviceDescriptor {
    At1VkSurface surface{};
    At1VkDevicePreference preference{};
    At1VkDeviceLostCallbackInfo deviceLostCallbackInfo{};
    At1VkUncapturedErrorCallbackInfo uncapturedErrorCallbackInfo{};
    At1VkText label{};
};
// Text storage is owned by the device.
struct At1VkDeviceInfo {
    uint32_t vendorID{}, deviceID{}, apiVersion{};
    At1VkDeviceType deviceType{};
    At1VkText device{}, description{};
};
struct At1VkLimits {
    uint64_t nonCoherentAtomSize{}, maxBufferSize{}, maxStorageBufferBindingSize{};
    uint32_t minUniformBufferOffsetAlignment{}, minStorageBufferOffsetAlignment{};
    uint32_t maxTextureDimension2D{}, maxDynamicStorageBuffersPerPipelineLayout{}, maxStorageBuffersPerShaderStage{};
};

// VkFormat, VkImageUsageFlags, VkBufferUsageFlags and VkImageAspectFlags.
enum At1VkTextureFormat : uint32_t {
    At1VkTextureFormat_Undefined = 0,
    At1VkTextureFormat_R8Unorm = 9, At1VkTextureFormat_R8Uint = 13, At1VkTextureFormat_RG8Unorm = 16,
    At1VkTextureFormat_RGBA8Unorm = 37, At1VkTextureFormat_RGBA8Uint = 41, At1VkTextureFormat_RGBA8UnormSrgb = 43,
    At1VkTextureFormat_BGRA8Unorm = 44, At1VkTextureFormat_BGRA8UnormSrgb = 50,
    At1VkTextureFormat_R16Uint = 74, At1VkTextureFormat_R16Float = 76, At1VkTextureFormat_RGBA16Float = 97,
    At1VkTextureFormat_R32Uint = 98, At1VkTextureFormat_R32Float = 100,
    At1VkTextureFormat_RG32Uint = 101, At1VkTextureFormat_RG32Float = 103, At1VkTextureFormat_RGB32Float = 106,
    At1VkTextureFormat_RGBA32Uint = 107, At1VkTextureFormat_RGBA32Float = 109,
    At1VkTextureFormat_D16Unorm = 124, At1VkTextureFormat_D32Float = 126,
    At1VkTextureFormat_D24UnormS8Uint = 129, At1VkTextureFormat_D32FloatS8Uint = 130,
    At1VkTextureFormat_BC1RGBAUnorm = 133, At1VkTextureFormat_BC2RGBAUnorm = 135, At1VkTextureFormat_BC3RGBAUnorm = 137
};
static const At1VkTextureUsage
    At1VkTextureUsage_None = 0, At1VkTextureUsage_TransferSrc = 1, At1VkTextureUsage_TransferDst = 2,
    At1VkTextureUsage_Sampled = 4, At1VkTextureUsage_Storage = 8, At1VkTextureUsage_ColorAttachment = 16,
    At1VkTextureUsage_DepthStencilAttachment = 32, At1VkTextureUsage_InputAttachment = 128;
static const At1VkBufferUsage
    At1VkBufferUsage_None = 0, At1VkBufferUsage_TransferSrc = 1, At1VkBufferUsage_TransferDst = 2,
    At1VkBufferUsage_Uniform = 16, At1VkBufferUsage_Storage = 32, At1VkBufferUsage_Index = 64,
    At1VkBufferUsage_Vertex = 128, At1VkBufferUsage_Indirect = 256;
enum At1VkImageAspect : uint32_t {
    At1VkImageAspect_Auto = 0, At1VkImageAspect_Color = 1, At1VkImageAspect_Depth = 2, At1VkImageAspect_Stencil = 4
};
struct At1VkSurfaceCapabilities {
    At1VkTextureUsage usages{};
    At1VkTextureFormat format{};
    uint32_t supportedAlpha{};
    size_t presentModeCount{};
    At1VkPresentMode presentModes[4]{};
};
struct At1VkSurfaceConfiguration {
    At1VkDevice device{};
    uint32_t width{}, height{}, maximumFrameLatency{2};
    At1VkTextureFormat format{};
    At1VkTextureUsage usage{At1VkTextureUsage_ColorAttachment};
    At1VkCompositeAlphaMode alphaMode{};
    At1VkPresentMode presentMode{At1VkPresentMode_Undefined};
};
struct At1VkAcquiredImage { At1VkTexture texture{}; At1VkAcquireResult status{}; };

// 2D array resources. Array layers are distinct from a volume's Z extent.
struct At1VkImageSize { uint32_t width{}, height{1}, layers{1}; };
struct At1VkImageOffset { uint32_t x{}, y{}; };
struct At1VkImageSlice {
    At1VkTexture texture{};
    uint32_t mipLevel{}, baseArrayLayer{};
    At1VkImageAspect aspect{};
    At1VkImageOffset origin{};
};
struct At1VkRect2D { uint32_t x{}, y{}, width{}, height{}; };
// VkBufferImageCopy units. Only offset is in bytes. Zero means tightly packed.
struct At1VkBufferPitch { uint64_t offset{}; uint32_t rowLength{}, imageHeight{}; };
struct At1VkBufferSlice { At1VkBuffer buffer{}; At1VkBufferPitch layout{}; };
enum At1VkMemory : uint32_t { At1VkMemory_Device, At1VkMemory_Upload, At1VkMemory_Readback };
struct At1VkBufferDescriptor {
    uint64_t size{};
    At1VkBufferUsage usage{};
    At1VkMemory memory{};
    At1VkText label{};
};
struct At1VkTextureDescriptor {
    At1VkImageSize size{};
    At1VkTextureFormat format{};
    At1VkTextureUsage usage{};
    uint32_t mipLevelCount{1};
    At1VkBool sceneSnapshot{}, trackDisplayPaint{};
    At1VkText label{};
};

// Descriptor tables and recorded programs.
static const At1VkShaderStage At1VkShaderStage_None = 0, At1VkShaderStage_Vertex = 1,
    At1VkShaderStage_Fragment = 16, At1VkShaderStage_Compute = 32;
enum At1VkDescriptorType : uint32_t {
    At1VkDescriptor_Sampler = 0, At1VkDescriptor_SampledImage = 2, At1VkDescriptor_StorageImage = 3,
    At1VkDescriptor_UniformBuffer = 6, At1VkDescriptor_StorageBuffer = 7,
    At1VkDescriptor_DynamicUniformBuffer = 8, At1VkDescriptor_DynamicStorageBuffer = 9,
    At1VkDescriptor_InputAttachment = 10
};
struct At1VkDescriptorSetLayoutEntry {
    uint32_t binding{};
    At1VkShaderStage visibility{};
    At1VkDescriptorType type{};
};
struct At1VkDescriptorSetEntry {
    uint32_t binding{};
    At1VkBuffer buffer{};
    uint64_t offset{}, size{0xffffffffffffffffull};
    At1VkSampler sampler{};
    At1VkTexture textureView{};
};
struct At1VkDescriptorSetLayoutDescriptor {
    size_t entryCount{};
    const At1VkDescriptorSetLayoutEntry *entries{};
    At1VkText label{};
};
struct At1VkDescriptorSetDescriptor {
    At1VkDescriptorSetLayout layout{};
    size_t entryCount{};
    const At1VkDescriptorSetEntry *entries{};
    At1VkText label{};
};
struct At1VkPipelineLayoutDescriptor {
    size_t descriptorSetLayoutCount{};
    const At1VkDescriptorSetLayout *descriptorSetLayouts{};
    uint32_t pushConstantBytes{};
    At1VkText label{};
};

enum At1VkAddressMode : uint32_t {
    At1VkAddressMode_Repeat, At1VkAddressMode_MirrorRepeat, At1VkAddressMode_ClampToEdge
};
enum At1VkFilterMode : uint32_t { At1VkFilterMode_Nearest, At1VkFilterMode_Linear };
enum At1VkMipmapFilterMode : uint32_t { At1VkMipmapFilterMode_Nearest, At1VkMipmapFilterMode_Linear };
enum At1VkCompareFunction : uint32_t {
    At1VkCompareFunction_Never, At1VkCompareFunction_Less, At1VkCompareFunction_Equal,
    At1VkCompareFunction_LessEqual, At1VkCompareFunction_Greater, At1VkCompareFunction_NotEqual,
    At1VkCompareFunction_GreaterEqual, At1VkCompareFunction_Always,
    At1VkCompareFunction_Undefined = 0x7fffffff
};
struct At1VkSamplerDescriptor {
    At1VkFilterMode magFilter{}, minFilter{};
    At1VkMipmapFilterMode mipmapFilter{};
    At1VkAddressMode addressModeU{At1VkAddressMode_ClampToEdge};
    At1VkAddressMode addressModeV{At1VkAddressMode_ClampToEdge};
    At1VkAddressMode addressModeW{At1VkAddressMode_ClampToEdge};
    float lodMinClamp{}, lodMaxClamp{32};
    At1VkCompareFunction compare{At1VkCompareFunction_Undefined};
    uint16_t maxAnisotropy{1};
    At1VkText label{};
};

// Vulkan graphics pipeline state.
enum At1VkCullMode : uint32_t { At1VkCullMode_None, At1VkCullMode_Front, At1VkCullMode_Back };
enum At1VkFrontFace : uint32_t { At1VkFrontFace_CCW, At1VkFrontFace_CW };
enum At1VkPrimitiveTopology : uint32_t {
    At1VkPrimitiveTopology_PointList, At1VkPrimitiveTopology_LineList, At1VkPrimitiveTopology_LineStrip,
    At1VkPrimitiveTopology_TriangleList, At1VkPrimitiveTopology_TriangleStrip
};
enum At1VkVertexStepMode : uint32_t { At1VkVertexStepMode_Vertex, At1VkVertexStepMode_Instance };
struct At1VkPrimitiveState {
    At1VkPrimitiveTopology topology{At1VkPrimitiveTopology_TriangleList};
    At1VkFrontFace frontFace{};
    At1VkCullMode cullMode{};
};
struct At1VkVertexAttribute {
    At1VkTextureFormat format{};
    uint32_t offset{}, shaderLocation{};
};
struct At1VkVertexBufferLayout {
    At1VkVertexStepMode stepMode{};
    uint32_t arrayStride{};
    size_t attributeCount{};
    const At1VkVertexAttribute *attributes{};
};
enum At1VkStencilOperation : uint32_t {
    At1VkStencilOperation_Keep, At1VkStencilOperation_Zero, At1VkStencilOperation_Replace,
    At1VkStencilOperation_IncrementClamp, At1VkStencilOperation_DecrementClamp, At1VkStencilOperation_Invert,
    At1VkStencilOperation_IncrementWrap, At1VkStencilOperation_DecrementWrap
};
// Binary layout of VkStencilOpState, including per-face masks.
struct At1VkStencilOpState {
    At1VkStencilOperation failOp{}, passOp{}, depthFailOp{};
    At1VkCompareFunction compareOp{At1VkCompareFunction_Always};
    uint32_t compareMask{0xffffffffu}, writeMask{0xffffffffu}, reference{};
};
struct At1VkDepthStencilState {
    At1VkTextureFormat format{};
    At1VkCompareFunction depthCompare{At1VkCompareFunction_Undefined};
    At1VkBool depthWriteEnabled{};
    At1VkStencilOpState front{}, back{};
};
enum At1VkBlendOperation : uint32_t {
    At1VkBlendOperation_Add, At1VkBlendOperation_Subtract, At1VkBlendOperation_ReverseSubtract,
    At1VkBlendOperation_Min, At1VkBlendOperation_Max
};
enum At1VkBlendFactor : uint32_t {
    At1VkBlendFactor_Zero, At1VkBlendFactor_One, At1VkBlendFactor_Src, At1VkBlendFactor_OneMinusSrc,
    At1VkBlendFactor_Dst, At1VkBlendFactor_OneMinusDst, At1VkBlendFactor_SrcAlpha,
    At1VkBlendFactor_OneMinusSrcAlpha, At1VkBlendFactor_DstAlpha, At1VkBlendFactor_OneMinusDstAlpha,
    At1VkBlendFactor_Constant, At1VkBlendFactor_OneMinusConstant, At1VkBlendFactor_SrcAlphaSaturated = 14,
    At1VkBlendFactor_Src1, At1VkBlendFactor_OneMinusSrc1, At1VkBlendFactor_Src1Alpha, At1VkBlendFactor_OneMinusSrc1Alpha
};
static const At1VkColorWriteMask At1VkColorWriteMask_None = 0, At1VkColorWriteMask_Red = 1,
    At1VkColorWriteMask_Green = 2, At1VkColorWriteMask_Blue = 4, At1VkColorWriteMask_All = 15;
// Binary layout of VkPipelineColorBlendAttachmentState.
struct At1VkAttachmentBlend {
    At1VkBool blendEnable{};
    At1VkBlendFactor srcColorBlendFactor{At1VkBlendFactor_One}, dstColorBlendFactor{};
    At1VkBlendOperation colorBlendOp{};
    At1VkBlendFactor srcAlphaBlendFactor{At1VkBlendFactor_One}, dstAlphaBlendFactor{};
    At1VkBlendOperation alphaBlendOp{};
    At1VkColorWriteMask colorWriteMask{At1VkColorWriteMask_All};
};
struct At1VkColorTargetState {
    At1VkTextureFormat format{};
    At1VkAttachmentBlend blend{};
};
struct At1VkVertexState {
    At1VkShaderModule module{};
    At1VkText entryPoint{};
    size_t bufferCount{};
    const At1VkVertexBufferLayout *buffers{};
};
struct At1VkFragmentState {
    At1VkShaderModule module{};
    At1VkText entryPoint{};
    size_t targetCount{};
    const At1VkColorTargetState *targets{};
};
struct At1VkComputeState { At1VkShaderModule module{}; At1VkText entryPoint{}; };
struct At1VkComputePipelineDescriptor {
    At1VkPipelineLayout layout{};
    At1VkComputeState compute{};
    At1VkText label{};
};
struct At1VkRenderPipelineDescriptor {
    At1VkPipelineLayout layout{};
    At1VkPrimitiveState primitive{};
    At1VkVertexState vertex{};
    const At1VkFragmentState *fragment{};
    const At1VkDepthStencilState *depthStencil{};
    At1VkBool nativeRaster{};
    At1VkText label{};
};

// Render pass attachment operations have VkAttachmentLoadOp and VkAttachmentStoreOp values.
enum At1VkLoadOp : uint32_t { At1VkLoadOp_Load, At1VkLoadOp_Clear, At1VkLoadOp_DontCare };
enum At1VkStoreOp : uint32_t { At1VkStoreOp_Store, At1VkStoreOp_DontCare };
union At1VkClearColor {
    float float32[4];
    uint32_t uint32[4];
    constexpr At1VkClearColor(double r=0, double g=0, double b=0, double a=0)
        : float32{float(r), float(g), float(b), float(a)} {}
};
struct At1VkRenderPassColorAttachment {
    At1VkTexture view{};
    At1VkClearColor clearValue{};
    At1VkLoadOp loadOp{At1VkLoadOp_DontCare};
    At1VkStoreOp storeOp{};
};
struct At1VkRenderPassDepthStencilAttachment {
    At1VkTexture view{};
    At1VkLoadOp depthLoadOp{At1VkLoadOp_DontCare}, stencilLoadOp{At1VkLoadOp_DontCare};
    At1VkStoreOp depthStoreOp{}, stencilStoreOp{};
    float depthClearValue{};
    uint32_t stencilClearValue{};
    At1VkBool depthReadOnly{}, stencilReadOnly{};
};
struct At1VkRenderPassDescriptor {
    size_t colorAttachmentCount{};
    const At1VkRenderPassColorAttachment *colorAttachments{};
    const At1VkRenderPassDepthStencilAttachment *depthStencilAttachment{};
    At1VkBuffer fieldSamples{};
    At1VkTexture orderedColor{}, orderedDepth{};
    At1VkBool snapshotFeedback{};
    uint32_t renderArea[4]{}; // x, y, width, height. All zero uses the full target.
    At1VkText label{};
};

/* Build-validated programs with immutable SPIR-V and descriptor metadata. */
typedef enum At1VkShaderProgram {
    At1VkShaderProgram_CaptureRgb = 1,
    At1VkShaderProgram_DepthExport = 2,
    At1VkShaderProgram_DepthPreserve = 3,
    At1VkShaderProgram_SurfaceResize = 4,
    At1VkShaderProgram_SurfaceRgb = 6,
    At1VkShaderProgram_WindowUi = 7,
    At1VkShaderProgram_Blit = 8,
    At1VkShaderProgram_Overlay = 9,
    At1VkShaderProgram_Canvas = 10,
    At1VkShaderProgram_Materials = 11,
    At1VkShaderProgram_RasterUtility = 12,
    At1VkShaderProgram_Ct24Local = 13,
    At1VkShaderProgram_RasterMaterial = 14,
    At1VkShaderProgram_RasterScreenLocal = 15,
    At1VkShaderProgram_RasterCoveredField = 16,
    At1VkShaderProgram_RasterMapOrdered = 17,
    At1VkShaderProgram_RasterMapLocal = 18,
    At1VkShaderProgram_FieldSignedColor = 19,
    At1VkShaderProgram_MaterialColorLocal = 20,
    At1VkShaderProgram_DepthImport = 21,
    At1VkShaderProgram_EffectProjection = 22,
    At1VkShaderProgram_RasterScreenPair = 23,
    /* SDK-only conformance programs; not present in the shipped registry. */
    At1VkShaderProgram_FixtureComputeStep = 1000,
    At1VkShaderProgram_FixtureComputeGrouped = 1001,
    At1VkShaderProgram_FixtureBufferWrite = 1002,
    At1VkShaderProgram_FixtureBufferRead = 1003,
    At1VkShaderProgram_FixtureImageWrite = 1004,
    At1VkShaderProgram_FixtureImageRead = 1005,
    At1VkShaderProgram_FixtureReplayRead = 1006,
    At1VkShaderProgram_FixtureRecycleRead = 1007,
    At1VkShaderProgram_FixtureDepthRead = 1008,
    At1VkShaderProgram_FixtureDepthWrite = 1009,
    At1VkShaderProgram_FixtureTint = 1010,
    At1VkShaderProgram_FixtureTintDual = 1011,
    At1VkShaderProgram_FixtureLocalColor = 1012,
    At1VkShaderProgram_FixtureLocalInteger = 1013,
    At1VkShaderProgram_FixturePreparedPair = 1014,
    At1VkShaderProgram_FixtureStageReuse = 1015,
    At1VkShaderProgram_FixtureMrtDepth = 1016,
    At1VkShaderProgram_FixtureDynamicTint = 1017,
    At1VkShaderProgram_FixtureUnusedBinding = 1018,
    At1VkShaderProgram_FixtureNoop = 1019,
    At1VkShaderProgram_FixtureBaseline = 1020,
    At1VkShaderProgram_FixtureSharedLayout = 1021,
    At1VkShaderProgram_FixtureTextureSampler = 1022,
    At1VkShaderProgram_FixtureRetainedState = 1023,
    At1VkShaderProgram_FixtureDescriptorAdmission = 1024,
} At1VkShaderProgram;

/* An immutable material value attached to an already compiled Vulkan program.
 * Creation never invokes shader or pipeline compilation. */
#define AT1_VK_RASTER_PARAMETER_WORDS 16
typedef struct At1VkRasterMaterialState {
    uint32_t parameters[AT1_VK_RASTER_PARAMETER_WORDS];
    At1VkBool depthTestEnabled;
    At1VkBool depthWriteEnabled;
    At1VkCompareFunction depthCompare;
    size_t colorCount;
    At1VkColorTargetState const * colors;
} At1VkRasterMaterialState;

extern "C" {

typedef struct At1VkResourceCounts {
    size_t buffers, textures, textureViews, descriptorSets, descriptorSetLayouts;
    size_t renderPipelines, computePipelines, pipelineLayouts, shaderModules, encoders;
} At1VkResourceCounts;

/* Recording work, not GPU time or a frame/present counter. State requests
 * name validated scene-recorder commands; materialCommands count individual
 * Vulkan dynamic-state/push commands. Descriptor counts name sets, while
 * descriptorBindCommands counts the consecutive native bind calls. */
typedef struct At1VkEncodingWorkCounts {
    uint64_t stateRequests, stateCommands;
    uint64_t materialRequests, materialCommands;
    uint64_t descriptorSetRequests, descriptorSets, descriptorBindCommands;
} At1VkEncodingWorkCounts;
/* Query from the encoder's single host owner, before Finish. No GPU wait. */
At1VkBool at1VkEncoderGetWorkCounts(At1VkEncoder encoder, At1VkEncodingWorkCounts *counts);

/* New native binding work. Malformed input shape is rejected before admission.
 * Scene owners reuse their retained descriptor handles without a creation call. */
typedef struct At1VkDescriptorWorkCounts {
    uint64_t requests, materializations, failures, nativeUpdates;
} At1VkDescriptorWorkCounts;
At1VkBool at1VkDescriptorSetLayoutGetWorkCounts(At1VkDescriptorSetLayout layout, At1VkDescriptorWorkCounts *counts);

typedef struct At1VkRenderDrawBinding {
    At1VkDescriptorSet set;
    uint32_t offsets[2];
    uint32_t offsetCount;
} At1VkRenderDrawBinding;

/* A native compute dispatch declares every descriptor set it uses. Dynamic
 * offsets are borrowed only for this call; recording copies the needed values. */
typedef struct At1VkComputeBinding {
    At1VkDescriptorSet set;
    size_t offsetCount;
    uint32_t const * offsets;
} At1VkComputeBinding;

/* Dependencies of one native compute operation. Descriptor sets retain their
 * buffers. A read-only, host-uploaded buffer with no GPU writer already has
 * its required read scope at submission and needs no extra declaration. */
typedef struct At1VkComputeUse {
    At1VkBuffer buffer;
    At1VkTexture image;
    At1VkBool writable;
} At1VkComputeUse;

typedef struct At1VkComputeDispatch {
    At1VkComputePipeline pipeline;
    At1VkComputeBinding sets[8];
    uint32_t workgroups[3];
} At1VkComputeDispatch;

typedef struct At1VkRenderDrawStream {
    At1VkBuffer buffer;
    uint64_t offset, size;
} At1VkRenderDrawStream;

typedef struct At1VkRenderDrawState {
    At1VkRenderPipeline pipeline;
    At1VkRenderDrawBinding sets[3]; /* texture, backdrop, sprite pose */
    At1VkRenderDrawStream streams[2];
    At1VkClearColor blend;
    uint32_t scissor[4];
    uint32_t setMask, vertexMask;
    At1VkBool setPipeline, setBlend, setScissor;
} At1VkRenderDrawState;


At1VkInstance at1VkCreateInstance(At1VkInstanceDescriptor const * descriptor);
/* Device creation selects the physical GPU against surface and enables its supported
 * native features once. No feature/limit renegotiation or secondary adapter owner. */
At1VkDevice at1VkCreateDevice(At1VkInstance instance, At1VkDeviceDescriptor const * descriptor);
At1VkStatus at1VkDeviceGetInfo(At1VkDevice device, At1VkDeviceInfo * info);
void at1VkDescriptorSetAddRef(At1VkDescriptorSet descriptorSet);
void at1VkDescriptorSetRelease(At1VkDescriptorSet descriptorSet);
void at1VkDescriptorSetLayoutRelease(At1VkDescriptorSetLayout descriptorSetLayout);
uint64_t at1VkBufferGetSize(At1VkBuffer buffer);
At1VkBufferUsage at1VkBufferGetUsage(At1VkBuffer buffer);
void * at1VkBufferHostPointer(At1VkBuffer buffer);
At1VkBool at1VkBufferFlush(At1VkBuffer buffer, uint64_t offset, uint64_t size);
At1VkBool at1VkBufferInvalidate(At1VkBuffer buffer, uint64_t offset, uint64_t size);
void at1VkBufferAddRef(At1VkBuffer buffer);
void at1VkBufferRelease(At1VkBuffer buffer);
void at1VkCommandBufferRelease(At1VkCommandBuffer commandBuffer);
/* The owner declares that entries in this batch are independent: no entry may
 * read another entry's output, and writes must address disjoint regions.
 * Dependencies are published once before the batch. Use separate calls for
 * ordered dispatches; the encoder inserts the required Vulkan dependency. */
void at1VkEncoderDispatch(At1VkEncoder encoder, At1VkComputeDispatch const * dispatches, size_t count,
                         At1VkComputeUse const * resources, size_t resourceCount);
void at1VkEncoderInsertDebugMarker(At1VkEncoder encoder, At1VkText label);
/* Each scope acquires its attachments, records one Vulkan dynamic rendering
 * instance and releases its outputs to their readers. Storage writes within a scope must be independent
 * or explicitly ordered by the shader's native interlock; dependencies between
 * separate draws belong at an explicit scope boundary. */
/* The pass borrows its encoder until End. Releasing the encoder cancels unfinished recording. */
At1VkRenderPass at1VkEncoderBeginColorInputPass(At1VkEncoder commandEncoder, At1VkRenderPassDescriptor const * descriptor);
/* Leading colorAttachments [0, inputCount) are also fragment inputs at the matching indices. */
At1VkRenderPass at1VkEncoderBeginColorInputsPass(At1VkEncoder commandEncoder, At1VkRenderPassDescriptor const * descriptor, uint32_t inputCount);
/* Clear the listed rectangles to the descriptor's attachment clear values.
 * Use STORE on every target. An attachment with loadOp Undefined discards the
 * contents inside the rectangles' bounding box; the caller must overwrite
 * every intervening pixel before reading it. Load preserves those pixels.
 * All rectangles must fit the render area. An empty list preserves all pixels. */
At1VkBool at1VkEncoderClearRenderRectangles(At1VkEncoder encoder, At1VkRenderPassDescriptor const *descriptor, size_t count, At1VkRect2D const *rects);
At1VkRenderPass at1VkEncoderBeginRenderPass(At1VkEncoder commandEncoder, At1VkRenderPassDescriptor const * descriptor);
void at1VkEncoderClearBuffer(At1VkEncoder commandEncoder, At1VkBuffer buffer, uint64_t offset, uint64_t size);
/* A native Upload page has one recording/submission owner. Reservation returns
 * its permanent mapped pointer, or null until a previous owner retires. Publish
 * the initialized bytes before Finish. Cancellation releases the page directly;
 * submission releases it at its exact timeline value. No staging copy occurs.
 */
void *at1VkEncoderReserveUpload(At1VkEncoder encoder, At1VkBuffer buffer, uint64_t capacity);
At1VkBool at1VkEncoderSealUpload(At1VkEncoder encoder, At1VkBuffer buffer, uint64_t bytes);
/* Byte ranges may share a buffer if they do not overlap. */
void at1VkEncoderCopyBufferToBuffer(At1VkEncoder commandEncoder, At1VkBuffer source, uint64_t sourceOffset, At1VkBuffer destination, uint64_t destinationOffset, uint64_t size);
At1VkBool at1VkEncoderCopyBufferToTexture(At1VkEncoder encoder, At1VkBufferSlice const * source, At1VkImageSlice const * destination, At1VkImageSize const * copySize);
void at1VkEncoderCopyTextureToBuffer(At1VkEncoder commandEncoder, At1VkImageSlice const * source, At1VkBufferSlice const * destination, At1VkImageSize const * copySize);
void at1VkEncoderCopyTextureToTexture(At1VkEncoder commandEncoder, At1VkImageSlice const * source, At1VkImageSlice const * destination, At1VkImageSize const * copySize);
/* Two independent scene planes from the same raster frontier, with one copy extent. */
void at1VkEncoderCopyTexturePair(At1VkEncoder encoder, At1VkImageSlice const sources[2], At1VkImageSlice const destinations[2], At1VkImageSize const * size);
/* Three independent scene attachments at a single capture or restore frontier. */
void at1VkEncoderCopyTextureTriple(At1VkEncoder encoder, At1VkImageSlice const sources[3], At1VkImageSlice const destinations[3], At1VkImageSize const * size);
/* Take ownership of queued device uploads before transferring this encoder to
 * a submit worker. The captured prefix precedes this command list. Later
 * uploads precede the next unsealed list (or empty submit). Repeated sealing
 * preserves the original cut. Cancelling the encoder or unsubmitted list
 * leaves the captured device uploads, including image initialization, in
 * author order for the next packet that consumes that prefix. */
At1VkBool at1VkEncoderSealPendingUploads(At1VkEncoder encoder);
/* A recording worker owns a stream for the lifetime of its private resources.
 * First seal the source encoder's device uploads on the publishing thread.
 * Between Enter and Leave, this thread's device writes and image initializations
 * belong to the stream. Leave attaches them after the sealed source prefix.
 * Pass a null encoder to Leave to cancel. Its private writes then precede
 * the next consumer of this stream. A scope is exclusive and thread-affine. */
At1VkUploadStream at1VkDeviceCreateUploadStream(At1VkDevice device);
void at1VkUploadStreamRelease(At1VkUploadStream stream);
At1VkBool at1VkUploadStreamEnter(At1VkUploadStream stream, At1VkEncoder encoder);
At1VkBool at1VkUploadStreamLeave(At1VkUploadStream stream, At1VkEncoder encoder);
/* Capture immutable resource initialization on a reusable dedicated stream.
 * Capture temporarily selects this stream over the current recording scope;
 * End restores that scope and returns a one-shot dependency for this capture
 * only, without submitting or retaining earlier independent captures.
 * Capture scopes are exclusive, thread-affine and strictly nested on one device.
 * A capture stream cannot subsequently enter ordinary recording scopes, and
 * capture rejects a stream that still owns ordinary unsubmitted writes.
 * Fresh image allocation and its contents must belong to the same capture.
 * Mutable writes remain in their explicitly selected ordinary upload stream. */
At1VkBool at1VkUploadStreamBeginCapture(At1VkUploadStream stream);
At1VkUploadReceipt at1VkUploadStreamEndCapture(At1VkUploadStream stream);
void at1VkUploadReceiptAddRef(At1VkUploadReceipt receipt);
void at1VkUploadReceiptRelease(At1VkUploadReceipt receipt);
/* True until a submission claims this initialization. Cancellation alone does
 * not consume it; a later reader can retain the same receipt. */
At1VkBool at1VkUploadReceiptPending(At1VkUploadReceipt receipt);
/* Metadata only, including inside a render pass. The source upload cut precedes
 * these initializations, then private recording uploads and consumer commands.
 * The resource owner keeps its receipt until a consumer has submitted it. */
At1VkBool at1VkEncoderUseUploadReceipt(At1VkEncoder encoder, At1VkUploadReceipt receipt);
At1VkCommandBuffer at1VkEncoderFinish(At1VkEncoder commandEncoder);
void at1VkEncoderRelease(At1VkEncoder commandEncoder);
void at1VkComputePipelineRelease(At1VkComputePipeline computePipeline);
At1VkDescriptorSet at1VkDeviceCreateDescriptorSet(At1VkDevice device, At1VkDescriptorSetDescriptor const * descriptor);
At1VkDescriptorSetLayout at1VkDeviceCreateDescriptorSetLayout(At1VkDevice device, At1VkDescriptorSetLayoutDescriptor const * descriptor);
At1VkBuffer at1VkDeviceCreateBuffer(At1VkDevice device, At1VkBufferDescriptor const * descriptor);
At1VkEncoder at1VkBeginEncoding(At1VkDevice device);
/* Validate operands and retain their allocations now. The sole owner may hand
 * this encoder to another thread, where Finish records its native commands. */
At1VkEncoder at1VkBeginDeferredEncoding(At1VkDevice device);
/* A nonzero process-unique recording identity, independent of recycled handle
 * addresses and native command pools. Reading it does not retain the encoder. */
uint64_t at1VkEncoderGetRecordingId(At1VkEncoder commandEncoder);
At1VkComputePipeline at1VkDeviceCreateComputePipeline(At1VkDevice device, At1VkComputePipelineDescriptor const * descriptor);
At1VkPipelineLayout at1VkDeviceCreatePipelineLayout(At1VkDevice device, At1VkPipelineLayoutDescriptor const * descriptor);
At1VkRenderPipeline at1VkDeviceCreateRenderPipeline(At1VkDevice device, At1VkRenderPipelineDescriptor const * descriptor);
/* Optional programs return null with a diagnostic on creation failure instead
 * of invoking the uncaptured-error callback. Device loss is still notified. */
At1VkRenderPipeline at1VkDeviceTryCreateRenderPipeline(At1VkDevice device, At1VkRenderPipelineDescriptor const * descriptor);
At1VkRenderPipeline at1VkCreateRasterMaterial(At1VkRenderPipeline program, At1VkRasterMaterialState const * state);
At1VkSampler at1VkDeviceCreateSampler(At1VkDevice device, At1VkSamplerDescriptor const * descriptor);
At1VkShaderModule at1VkLoadShaderProgram(At1VkDevice device, At1VkShaderProgram program);
At1VkTexture at1VkDeviceCreateTexture(At1VkDevice device, At1VkTextureDescriptor const * descriptor);
At1VkBool at1VkDeviceHasFeature(At1VkDevice device, At1VkFeatureName feature);
At1VkStatus at1VkDeviceGetLimits(At1VkDevice device, At1VkLimits * limits);
void at1VkDeviceRelease(At1VkDevice device);
At1VkSurface at1VkCreateSurface(At1VkInstance instance, At1VkSurfaceDescriptor const * descriptor);
void at1VkInstanceRelease(At1VkInstance instance);
void at1VkPipelineLayoutRelease(At1VkPipelineLayout pipelineLayout);
/* Notification for an already submitted timeline value. Never flushes or
 * submits hidden work. The callback runs outside the queue lock. */
void at1VkOnSubmissionComplete(At1VkDevice device, At1VkSubmissionIndex submission, At1VkSubmissionCallbackInfo callbackInfo);
/* Buffer uploads accept arbitrary byte ranges. Clear offsets and sizes remain word-aligned. */
At1VkBool at1VkUploadBuffer(At1VkDevice device, At1VkBuffer buffer, uint64_t bufferOffset, void const * data, size_t size);
/* Host data may begin at any byte offset. Buffer-to-image copies require GPU alignment. */
At1VkBool at1VkUploadTexture(At1VkDevice device, At1VkImageSlice const * destination, void const * data, size_t dataSize, At1VkBufferPitch const * dataLayout, At1VkImageSize const * writeSize);
/* The current upload stream retains both resources through GPU completion. */
At1VkBool at1VkUploadTextureFromBuffer(At1VkDevice device, At1VkImageSlice const * destination, At1VkBuffer source, At1VkBufferPitch const * sourceLayout, At1VkImageSize const * writeSize);

/* Complete, tightly packed RGBA8 mip levels from level 0. No partial upload on invalid input. */
typedef struct At1VkRgba8MipData {
    void const * pixels; /* Byte-addressable source, no host alignment requirement. */
    size_t wordCount; /* Number of RGBA8 texels. */
} At1VkRgba8MipData;
At1VkBool at1VkUploadRgba8MipChain(At1VkDevice device, At1VkTexture texture, uint32_t mipCount, At1VkRgba8MipData const * mips);
void at1VkRenderPassDraw(At1VkRenderPass renderPassEncoder, uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance);
/* Apply the pending state and record this draw under the same encoder lease. */
void at1VkRenderPassDrawWithState(At1VkRenderPass pass, At1VkRenderDrawState const * state, uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance);
/* Absolute uint32_t indices. The producer validates each referenced vertex
 * when publishing its immutable stream. firstIndex is in elements. */
void at1VkRenderPassDrawIndexedWithState(At1VkRenderPass pass, At1VkRenderDrawState const * state, At1VkBuffer indices, uint32_t indexCount, uint32_t firstIndex, uint32_t firstInstance);
/* Trusted GPU-generated non-indexed arguments: four uint32_t words per draw.
 * All arguments must reference the bound streams. A nonzero firstInstance
 * requires IndirectFirstInstance. Count draws require MultiDrawIndirectCount.
 * The encoder retains and transitions both buffers; no CPU readback. */
void at1VkRenderPassDrawIndirectWithState(At1VkRenderPass pass, At1VkRenderDrawState const * state, At1VkBuffer arguments, uint64_t offset, uint32_t drawCount);
void at1VkRenderPassDrawIndirectCountWithState(At1VkRenderPass pass, At1VkRenderDrawState const * state, At1VkBuffer arguments, uint64_t offset, At1VkBuffer count, uint64_t countOffset, uint32_t maxDrawCount);
void at1VkRenderPassEnd(At1VkRenderPass renderPassEncoder);
void at1VkRenderPassSetDescriptorSet(At1VkRenderPass renderPassEncoder, uint32_t setIndex, At1VkDescriptorSet set, size_t dynamicOffsetCount, uint32_t const * dynamicOffsets);
void at1VkRenderPassSetBlendConstant(At1VkRenderPass renderPassEncoder, At1VkClearColor const * color);
void at1VkRenderPassSetPipeline(At1VkRenderPass renderPassEncoder, At1VkRenderPipeline pipeline);
void at1VkRenderPassSetScissorRect(At1VkRenderPass renderPassEncoder, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
void at1VkRenderPassSetStencilReference(At1VkRenderPass renderPassEncoder, uint32_t reference);
void at1VkRenderPassSetVertexBuffer(At1VkRenderPass renderPassEncoder, uint32_t slot, At1VkBuffer buffer, uint64_t offset, uint64_t size);
void at1VkRenderPassSetViewport(At1VkRenderPass renderPassEncoder, float x, float y, float width, float height, float minDepth, float maxDepth);

void at1VkRenderPipelineAddRef(At1VkRenderPipeline renderPipeline);
void at1VkRenderPipelineRelease(At1VkRenderPipeline renderPipeline);
void at1VkSamplerRelease(At1VkSampler sampler);
void at1VkShaderModuleRelease(At1VkShaderModule shaderModule);
void at1VkSurfaceConfigure(At1VkSurface surface, At1VkSurfaceConfiguration const * config);
/* Request full, unclipped ownership of each image across successful presentations. */
void at1VkSurfaceConfigurePreservingContents(At1VkSurface surface, At1VkSurfaceConfiguration const * config);
/* Declare the opaque identity of all pixels in this acquisition after submission.
 * Returns the last successfully presented identity for the same retained image,
 * or zero for unknown contents. A caller must still submit and present the image. */
uint64_t at1VkTextureSetPresentationContent(At1VkTexture texture, uint64_t content);
// Attach a reacquired image to this submission when its retained pixels match.
// On a miss, records the desired tag for the caller's ordinary complete paint.
At1VkBool at1VkEncoderReusePresentation(At1VkEncoder encoder, At1VkTexture texture, uint64_t content);
/* Keep the preferred sRGB-space format on replacement when available.
 * Otherwise choose a supported UNORM format first. The result owns no handles. */
At1VkStatus at1VkSurfaceGetCapabilities(At1VkSurface surface, At1VkDevice device,
    At1VkTextureFormat preferred, At1VkSurfaceCapabilities *capabilities);
/* wait=false never blocks on frame admission or acquire. Exactly one successful
 * submission may use an acquired image; all its command buffers belong to that
 * submission. Vulkan presentation completion is distinct from queue completion. */
void at1VkSurfaceGetCurrentTexture(At1VkSurface surface, At1VkBool wait, At1VkAcquiredImage * surfaceTexture);
At1VkStatus at1VkSurfacePresent(At1VkSurface surface);
void at1VkSurfaceUnconfigure(At1VkSurface surface);
void at1VkSurfaceRelease(At1VkSurface surface);
uint32_t at1VkTextureGetArrayLayers(At1VkTexture texture);
At1VkTextureFormat at1VkTextureGetFormat(At1VkTexture texture);
uint32_t at1VkTextureGetHeight(At1VkTexture texture);
uint32_t at1VkTextureGetMipLevelCount(At1VkTexture texture);
At1VkTextureUsage at1VkTextureGetUsage(At1VkTexture texture);
// Identity of the last submitted paint. Zero while an unsubmitted writer
// owns this image. Compare under the renderer's ordinary queue ownership.
uint64_t at1VkTextureDisplayPaint(At1VkTexture texture);
// Inspect the immutable WSI lease, without touching swapchain state.
uint32_t at1VkTextureGetSurfaceImageIndex(At1VkTexture texture, uint64_t *swapchain);
uint32_t at1VkTextureGetWidth(At1VkTexture texture);
At1VkTexture at1VkTextureAddRef(At1VkTexture texture);
void at1VkTextureRelease(At1VkTexture texture);
// Transfer an exclusively held, matching sampled allocation for a complete new upload.
// A descriptor, pending command, submitted command or other owner prevents reuse.
At1VkTexture at1VkTakeRetiredSampledTexture(At1VkTexture * owner, At1VkTextureFormat format,
                                           uint32_t width, uint32_t height, uint32_t mipCount);
void at1VkGetResourceCounts(At1VkDevice device, At1VkResourceCounts *counts);
// Allocator suballocation sizes of live buffers and owned images, excluding swapchain images.
void at1VkGetAllocationBytes(At1VkDevice device, uint64_t *buffers, uint64_t *images);
At1VkSubmissionIndex at1VkSubmit(At1VkDevice device, size_t commandCount, At1VkCommandBuffer const *commands);
/* The submit thread calls admitted exactly once, with zero on rejection or
 * the reserved timeline value after it detaches this submission's uploads.
 * A nonzero notification precedes vkQueueSubmit2. The callback must only
 * signal the producer and return, as this thread still owns the graphics
 * queue. The return value acknowledges successful native submission. */
At1VkSubmissionIndex at1VkSubmitWithAdmission(At1VkDevice device, size_t commandCount,
    At1VkCommandBuffer const *commands, At1VkSubmissionAdmissionCallback admitted, void *userdata);
// Returns completion of the specified receipt, or queue idleness for a null receipt.
At1VkBool at1VkDevicePoll(At1VkDevice device, At1VkBool wait, At1VkSubmissionIndex const *submissionIndex);
/* Last timeline completion observed by a poll; never polls or waits itself. */
At1VkSubmissionIndex at1VkDeviceGetCompletedSubmissionIndex(At1VkDevice device);
// Sample the native timeline up to a previously returned submission index.
// This does not wait, reclaim resources, or run completion callbacks.
At1VkSubmissionIndex at1VkDeviceObserveCompletedPrefix(At1VkDevice device, At1VkSubmissionIndex submitted);
// Wait for a nonzero, previously returned receipt. No queue retirement,
// resource release, or success callbacks on the observing thread.
At1VkBool at1VkDeviceWaitSubmitted(At1VkDevice device, At1VkSubmissionIndex submitted);
void at1VkSetLogCallback(At1VkLogCallback callback, void *userdata);
void at1VkSetLogLevel(At1VkLogLevel level);
/* Ordered single-sample access to RGBA8Unorm and R32Uint storage images. */
At1VkBool at1VkDeviceHasOrderedFragmentInterlock(At1VkDevice device);
void at1VkFinishQueueTiming(At1VkDevice device);

#define AT1_VK_PIPELINE_CACHE_MAX_BYTES (16u * 1024u * 1024u)
typedef void (*At1VkPipelineCacheSink)(uint8_t const *data, size_t size, void *userdata);
/* Vulkan only. Configure once, before creating pipelines. Optional seed bytes
 * come from this same Vulkan export API and remain borrowed during this call. */
At1VkBool at1VkDeviceEnablePipelineCache(At1VkDevice device, uint8_t const *seed, size_t size);
/* Call after pipeline creation has stopped. The sink borrows data for one
 * synchronous invocation. No queue completion wait is needed. */
At1VkBool at1VkDeviceExportPipelineCache(At1VkDevice device, At1VkPipelineCacheSink sink, void *userdata);

} // extern "C"

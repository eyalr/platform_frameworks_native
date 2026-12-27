#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef VK_KHR_shader_quad_control
#define VK_KHR_SHADER_QUAD_CONTROL_EXTENSION_NAME "VK_KHR_shader_quad_control"
constexpr auto VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_QUAD_CONTROL_FEATURES_KHR =
        static_cast<VkStructureType>(1000235000);
struct VkPhysicalDeviceShaderQuadControlFeaturesKHR {
    VkStructureType sType;
    void* pNext;
    VkBool32 shaderQuadControl;
};
#endif

namespace {
constexpr auto colorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr uint64_t fenceTimeout = 30'000'000'000;
void check(VkResult result, const char* where) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::string(where) + " returned VkResult " +
                                 std::to_string(result));
    }
}

struct Options {
    std::string shaders;
    std::string csv;
    uint32_t deviceIndex = 0;
    unsigned samples = 40;
    unsigned exactOrderSeed = 0x57e3ab2f;
    bool forceCore = false;
    bool pilot = false;
    bool useStamp = false;
    bool loadScratch = false;
    bool measureShared = false;
    bool requireShared = false;
    bool baselineOnly = false;
    bool enableValidationLayer = false;
    bool damage = false;
    bool exact = false;
    bool exactStamp = false;
    bool exactSmallOnly = false;
    bool exactNegative = false;
    bool recordCost = false;
    bool damageDenseOnly = false;
    std::string damageFault;
};

Options options(int argc, char** argv) {
    Options result;
    bool samplesSpecified = false;
    for (int i = 1; i < argc; ++i) {
        const std::string flag = argv[i];
        const auto argument = [&] {
            if (++i >= argc) {
                throw std::runtime_error("Missing value for " + flag);
            }
            return argv[i];
        };
        if (flag == "--shaders") {
            result.shaders = argument();
        } else if (flag == "--device") {
            result.deviceIndex = std::stoul(argument());
        } else if (flag == "--samples") {
            result.samples = std::stoul(argument());
            samplesSpecified = true;
        } else if (flag == "--exact-order-seed") {
            result.exactOrderSeed = std::stoul(argument());
        } else if (flag == "--csv") {
            result.csv = argument();
        } else if (flag == "--force-core") {
            result.forceCore = true;
        } else if (flag == "--stamp") {
            result.useStamp = true;
        } else if (flag == "--load-scratch") {
            result.loadScratch = true;
        } else if (flag == "--conditional-pilot") {
            result.pilot = true;
        } else if (flag == "--measure-shared") {
            result.measureShared = true;
        } else if (flag == "--require-shared") {
            result.requireShared = true;
        } else if (flag == "--baseline-only") {
            result.baselineOnly = true;
        } else if (flag == "--damage" || flag == "--damage-dense-only") {
            result.damage = true;
            result.useStamp = true;
            result.damageDenseOnly |= flag == "--damage-dense-only";
        } else if (flag == "--exact-small-only") {
            result.exact = true;
            result.exactStamp = true;
            result.exactSmallOnly = true;
            result.useStamp = true;
        } else if (flag == "--exact" || flag == "--exact-negative" || flag == "--exact-stamp") {
            result.exact = true;
            result.exactStamp |= flag == "--exact-stamp";
            result.exactNegative |= flag == "--exact-negative";
            result.useStamp = true;
        } else if (flag == "--damage-negative") {
            result.damageFault = argument();
        } else if (flag == "--record-cost") {
            result.recordCost = true;
        } else if (flag == "--validation") {
            result.enableValidationLayer = true;
        } else {
            throw std::runtime_error("Unknown argument " + flag);
        }
    }
    if (result.damage && !samplesSpecified) {
        result.samples = result.damageFault.empty() ? 42 : 0;
    }
    if (result.exact && !samplesSpecified) {
        result.samples = result.exactNegative ? 0 : result.recordCost ? 6000 : 18;
    }
    if ((result.exactSmallOnly && result.exactNegative) ||
        (result.recordCost && (!result.exact || result.exactNegative)) ||
        (result.exact && (result.damage || result.samples % 6 || result.requireShared ||
                          result.measureShared || (result.exactNegative && result.samples))) ||
        result.shaders.empty() || (result.requireShared && result.baselineOnly) ||
        (result.useStamp && (result.baselineOnly || result.forceCore || result.pilot)) ||
        (result.loadScratch && !result.useStamp) ||
        (result.damage && (result.samples % 6 || result.requireShared || result.measureShared)) ||
        (!result.damageFault.empty() &&
         (!result.damage || result.damageDenseOnly || result.samples ||
          (result.damageFault != "stale" && result.damageFault != "clip-padding"))) ||
        result.samples > 10000) {
        throw std::runtime_error("Usage: kawase-vulkan-replay --shaders DIRECTORY "
                                 "[--device INDEX] [--samples 0..10000] [--csv FILE] "
                                 "[--validation] "
                                 "[--baseline-only] [--require-shared] [--force-core] "
                                 "[--stamp [--load-scratch] | --conditional-pilot] [--measure-shared] "
                                 "[--damage [--damage-negative stale|clip-padding] | "
                                 "--damage-dense-only] [--exact [--exact-stamp] | --exact-negative] [--exact-order-seed N] [--record-cost] [--exact-small-only]");
    }
    return result;
}

struct Geometry {
    float bounds[4];
    float inverseSize[2];
    float inverseScale;
    float radius;
    uint32_t axis;
};

static_assert(offsetof(Geometry, axis) == 32 && sizeof(Geometry) == 36);

struct Case {
    std::string label;
    VkExtent2D source;
    VkExtent2D output;
    VkRect2D draw;
    Geometry geometry;
    unsigned pattern;
    bool timing;
    VkExtent2D logicalInput;
    VkExtent2D logicalOutput;

    VkDeviceSize byteCount() const {
        return VkDeviceSize(output.width) * output.height * 4;
    }
};

Case setupCase(std::string label, VkExtent2D source, VkExtent2D output, float radius,
               uint32_t axis, unsigned pattern, bool timing,
               VkOffset2D origin = {}, VkExtent2D content = {}, float inverseScale = 0.5f,
               VkOffset2D clampOrigin = {}, VkExtent2D logicalOutput = {}) {
    if (!content.width) {
        content = source;
    }
    Case test{std::move(label), source, output, {origin, {}}, {}, pattern, timing};
    test.draw.extent = {output.width - origin.x, output.height - origin.y};
    test.logicalInput = content;
    test.logicalOutput = logicalOutput.width ? logicalOutput :
            VkExtent2D{uint32_t(std::round(content.width / inverseScale)),
                       uint32_t(std::round(content.height / inverseScale))};
    constexpr float inset = 0.5001f;
    test.geometry = {{clampOrigin.x + inset, clampOrigin.y + inset,
                      content.width - inset, content.height - inset},
                     {1.0f / source.width, 1.0f / source.height},
                     inverseScale, radius, axis};
    for (int i = 0; i < 2; ++i) {
        auto& lower = test.geometry.bounds[i];
        auto& upper = test.geometry.bounds[i + 2];
        if (upper < lower) {
            lower = upper = (lower + upper) * 0.5f;
        }
    }
    return test;
}

struct StampRegions {
    VkRect2D seed;
    VkRect2D tail;
    VkRect2D interior;
    std::array<int32_t, 2> edge;
};

StampRegions stampRegions(const Case& test) {
    const auto [width, height] = test.output;
    const auto [logicalWidth, logicalHeight] = test.logicalOutput;
    const auto [sourceWidth, sourceHeight] = test.logicalInput;
    const auto [offsetX, offsetY] = test.draw.offset;
    const int64_t area = int64_t(width) * height;
    if (!sourceWidth || !sourceHeight || sourceWidth > logicalWidth ||
        sourceHeight > logicalHeight || logicalWidth > width || logicalHeight > height ||
        (logicalWidth > width / 2 && logicalHeight > height / 2) ||
        area < 256 + std::min(width, height) || !std::isfinite(test.geometry.radius) ||
        test.geometry.radius <= 0) {
        return {};
    }
    const float scale = 1.0f / test.geometry.inverseScale;
    const auto limit = [&](uint32_t source, uint32_t logical, uint32_t extent) {
        const double first = std::ceil((source + 0.5) * scale + test.geometry.radius - 0.5);
        return first >= extent ? extent : std::max(logical, uint32_t(first));
    };
    const uint32_t x = limit(sourceWidth, logicalWidth, width);
    const uint32_t y = limit(sourceHeight, logicalHeight, height);
    const int64_t reuseX = int64_t(width - x) * height;
    const int64_t reuseY = int64_t(height - y) * width;
    const bool horizontal = reuseX >= reuseY;
    const int64_t reused = std::max(reuseX, reuseY);
    const uint32_t seedLength = horizontal ? height : width;
    if (reused < area - area / 2 || reused - seedLength < 256 ||
        (horizontal ? int32_t(x) <= offsetX : int32_t(y) <= offsetY)) {
        return {};
    }
    if (horizontal) {
        return {{{int32_t(x), offsetY}, {1, height - offsetY}},
                {{int32_t(x), offsetY}, {width - x, height - offsetY}},
                {test.draw.offset, {x - offsetX, height - offsetY}},
                {int32_t(x), int32_t(height) - 1}};
    }
    return {{{offsetX, int32_t(y)}, {width - offsetX, 1}},
            {{offsetX, int32_t(y)}, {width - offsetX, height - y}},
            {test.draw.offset, {width - offsetX, y - offsetY}},
            {int32_t(width) - 1, int32_t(y)}};
}

std::vector<uint8_t> sourcePixels(const Case& test) {
    const auto width = test.source.width;
    const auto height = test.source.height;
    std::vector<uint8_t> bytes(size_t(width) * height * 4);
    std::mt19937 generator(0x772AC4 + test.pattern);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const auto p = (size_t(y) * width + x) * 4;
            switch (test.pattern % 4) {
                case 0:
                    bytes[p] = uint8_t(x * 255 / std::max(1u, width - 1));
                    bytes[p + 1] = uint8_t(y * 255 / std::max(1u, height - 1));
                    bytes[p + 2] = uint8_t(x * 7 + y * 17);
                    break;
                case 1:
                    bytes[p] = uint8_t(generator());
                    bytes[p + 1] = uint8_t(generator());
                    bytes[p + 2] = uint8_t(generator());
                    break;
                case 2:
                    bytes[p] = uint8_t((x ^ y) & 1 ? 0xff : 0);
                    bytes[p + 1] = x == width / 2 ? 0xff : 0;
                    bytes[p + 2] = y == height / 2 ? 0xff : 0;
                    break;
                default:
                    bytes[p] = 113;
                    bytes[p + 1] = 21;
                    bytes[p + 2] = 207;
                    break;
            }
            bytes[p + 3] = uint8_t(generator());
        }
    }
    return bytes;
}

struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
};

struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    bool coherent{};
};

struct Sample {
    double hostMicroseconds;
    double processMicroseconds;
    double gpuMicroseconds;
    double recordMicroseconds = 0;
};
}

namespace {
class Replay {
public:
    enum class Mode { Baseline, FullQuads, CoreQuads, Stamp };
    enum class ExactHistory { Comparable, NewGeometry, Ineligible };
    struct ExactResources {
        Image priorInput;
        Image priorLag;
        std::array<Image, 2> masks;
        VkFramebuffer priorLagFramebuffer{};
        std::array<VkFramebuffer, 2> maskFramebuffers{};
        std::array<VkExtent2D, 2> maskBackings{};
        VkDescriptorSet copy{};
        VkDescriptorSet compare{};
        std::array<VkDescriptorSet, 2> reduce{};
        std::array<VkDescriptorSet, 2> finish{};
    };

    struct Target {
        explicit Target(Replay& parent) : replay(parent) {}
        ~Target();

        Replay& replay;
        Image source;
        Image color;
        Image scratch;
        Buffer staging;
        VkFramebuffer framebuffer{};
        VkFramebuffer scratchFramebuffer{};
        VkDescriptorSet descriptor{};
        VkDescriptorSet scratchDescriptor{};
        VkCommandBuffer command{};
        std::unique_ptr<ExactResources> exact;
    };

    ~Replay();
    void initialize(const Options& opts);
    bool run(const Case& test, unsigned samples, std::ostream* csv);
    bool runExact(const Case& test, VkRect2D edit, bool alphaOnly, ExactHistory history,
                  bool injectFault, unsigned samples, std::ostream* csv);
    bool runDamage(const Case& test, VkRect2D changedSource, bool expectPartial,
                   unsigned samples, const std::string& fault, std::ostream* csv);

private:
    void initializeDevice(const Options& opts);
    void initializeGraphics(const std::string& directory);
    void prepare(Target& target, const Case& test);
    void prepareExact(Target& target, const Case& test);
    void recordExact(VkCommandBuffer command, const Target& target, const Case& test);
    VkDescriptorSet imageSet(std::initializer_list<VkDescriptorImageInfo> images);
    VkFramebuffer framebuffer(const Image& image, VkExtent2D size);
    VkShaderModule shader(const std::string& file);
    VkPipeline pipeline(VkShaderModule vertex, VkShaderModule fragment);
    void createImage(Image& image, VkExtent2D extent, VkImageUsageFlags usage);
    void createBuffer(Buffer& buffer, VkDeviceSize bytes);
    uint32_t memoryType(uint32_t mask, VkMemoryPropertyFlags required,
                        VkMemoryPropertyFlags preferred);
    void begin(VkCommandBuffer command);
    void submit(VkCommandBuffer command);
    Sample render(const Target& target, const Case& test, VkPipeline pipeline, bool timed,
                  const StampRegions* stamp = nullptr, const VkRect2D* damage = nullptr);
    void upload(const Target& target, const Case& test, VkImageLayout oldLayout,
                const std::vector<uint8_t>* sourceOverride = nullptr);
    std::vector<uint8_t> read(const Target& target, const Case& test, const Image* mask = nullptr);
    const char* modeName() const;
    std::string variantName() const;
    uint32_t tailStart(const Case& test) const;

    VkInstance instance{};
    VkPhysicalDevice physicalDevice{};
    VkDevice device{};
    VkQueue queue{};
    uint32_t timestampBits{};
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memory{};
    Mode mode = Mode::Baseline;
    VkCommandPool commandPool{};
    VkFence fence{};
    VkQueryPool queryPool{};
    VkSampler sampler{};
    VkSampler nearestSampler{};
    VkDescriptorSetLayout setLayout{};
    VkDescriptorPool descriptors{};
    VkPipelineLayout pipelineLayout{};
    VkRenderPass pass{};
    VkRenderPass scratchPass{};
    VkRenderPass loadPass{};
    VkPipeline baseline{};
    VkPipeline shared{};
    VkPipeline instrumented{};
    VkPipeline sharedY{};
    VkPipeline instrumentedY{};
    VkPipeline stampCopy{};
    VkPipeline copyInput{};
    VkPipeline reduceInput{};
    VkPipeline reduceMask{};
    VkPipeline exactFinal{};
    bool pilot{};
    bool loadScratch{};
    bool requireShared{};
    bool measureShared{};
    bool damageReplay{};
    bool exactReplay{};
    bool exactStamp{};
    unsigned exactOrderSeed{};
    bool recordCost{};
};

Replay::Target::~Target() {
    const auto device = replay.device;
    if (command) vkFreeCommandBuffers(device, replay.commandPool, 1, &command);
    if (descriptor) vkFreeDescriptorSets(device, replay.descriptors, 1, &descriptor);
    if (scratchDescriptor) vkFreeDescriptorSets(device, replay.descriptors, 1, &scratchDescriptor);
    vkDestroyFramebuffer(device, scratchFramebuffer, nullptr);
    vkDestroyFramebuffer(device, framebuffer, nullptr);
    if (exact) {
        for (const auto set : {exact->copy, exact->compare, exact->reduce[0], exact->reduce[1],
                               exact->finish[0], exact->finish[1]}) {
            if (set) vkFreeDescriptorSets(device, replay.descriptors, 1, &set);
        }
        for (const auto fb : {exact->priorLagFramebuffer, exact->maskFramebuffers[0],
                              exact->maskFramebuffers[1]}) {
            vkDestroyFramebuffer(device, fb, nullptr);
        }
    }
    std::vector<Image> images{source, color, scratch};
    if (exact) {
        images.insert(images.end(), {exact->priorInput, exact->priorLag, exact->masks[0],
                                     exact->masks[1]});
    }
    for (const auto& image : images) {
        vkDestroyImageView(device, image.view, nullptr);
        vkDestroyImage(device, image.image, nullptr);
        vkFreeMemory(device, image.memory, nullptr);
    }
    vkDestroyBuffer(device, staging.buffer, nullptr);
    vkFreeMemory(device, staging.memory, nullptr);
}

Replay::~Replay() {
    if (device) {
        for (const auto pipeline : {copyInput, reduceInput, reduceMask, exactFinal}) {
            vkDestroyPipeline(device, pipeline, nullptr);
        }
        vkDestroyPipeline(device, stampCopy, nullptr);
        vkDestroyPipeline(device, instrumentedY, nullptr);
        vkDestroyPipeline(device, sharedY, nullptr);
        vkDestroyPipeline(device, instrumented, nullptr);
        vkDestroyPipeline(device, shared, nullptr);
        vkDestroyPipeline(device, baseline, nullptr);
        vkDestroyRenderPass(device, scratchPass, nullptr);
        vkDestroyRenderPass(device, loadPass, nullptr);
        vkDestroyRenderPass(device, pass, nullptr);
        vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        vkDestroyDescriptorPool(device, descriptors, nullptr);
        vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        vkDestroySampler(device, nearestSampler, nullptr);
        vkDestroySampler(device, sampler, nullptr);
        vkDestroyQueryPool(device, queryPool, nullptr);
        vkDestroyFence(device, fence, nullptr);
        vkDestroyCommandPool(device, commandPool, nullptr);
        vkDestroyDevice(device, nullptr);
    }
    vkDestroyInstance(instance, nullptr);
}

const char* Replay::modeName() const {
    switch (mode) {
        case Mode::Baseline: return "baseline-only";
        case Mode::FullQuads: return "full-quads";
        case Mode::CoreQuads: return "core-quads";
        case Mode::Stamp: return "split-stamp";
    }
    return "unknown";
}

std::string Replay::variantName() const {
    if (mode == Mode::Stamp) {
        return loadScratch ? "split-stamp-load" : modeName();
    }
    return pilot ? modeName() : std::string(modeName()) + "-tail";
}

uint32_t Replay::tailStart(const Case& test) const {
    const auto& geometry = test.geometry;
    const auto& draw = test.draw;
    const auto origin = uint32_t(geometry.axis ? draw.offset.y : draw.offset.x);
    const auto end = origin + (geometry.axis ? draw.extent.height : draw.extent.width);
    if (geometry.radius <= 0 || geometry.inverseScale <= 0) {
        return end;
    }
    const auto first = (double(geometry.bounds[geometry.axis + 2]) + 1.0) /
            double(geometry.inverseScale) + double(geometry.radius) - 0.5;
    return uint32_t(std::clamp(std::ceil(first), double(origin), double(end)));
}

void Replay::initializeDevice(const Options& opts) {
    uint32_t loaderVersion = VK_API_VERSION_1_0;
    const auto versionFn = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
            vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    if (versionFn) {
        check(versionFn(&loaderVersion), "vkEnumerateInstanceVersion");
    }
    if (loaderVersion < VK_API_VERSION_1_1) {
        throw std::runtime_error("A Vulkan 1.1 or newer loader is required");
    }

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "kawase-vulkan-replay";
    app.apiVersion = std::min(loaderVersion, VK_API_VERSION_1_3);
    const char* validation = "VK_LAYER_KHRONOS_validation";
    VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instanceInfo.pApplicationInfo = &app;
    if (opts.enableValidationLayer) {
        instanceInfo.enabledLayerCount = 1;
        instanceInfo.ppEnabledLayerNames = &validation;
    }
    check(vkCreateInstance(&instanceInfo, nullptr, &instance), "vkCreateInstance");

    uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices");
    if (opts.deviceIndex >= count) {
        throw std::runtime_error("Requested Vulkan device index unavailable. Device count is " +
                                 std::to_string(count));
    }
    std::vector<VkPhysicalDevice> devices(count);
    check(vkEnumeratePhysicalDevices(instance, &count, devices.data()),
          "vkEnumeratePhysicalDevices");
    physicalDevice = devices[opts.deviceIndex];

    VkPhysicalDeviceSubgroupProperties subgroup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                            &subgroup};
    vkGetPhysicalDeviceProperties2(physicalDevice, &properties2);
    properties = properties2.properties;
    const auto apiVersion = std::min(app.apiVersion, properties.apiVersion);
    if (apiVersion < VK_API_VERSION_1_1) {
        throw std::runtime_error("A Vulkan 1.1 or newer physical device is required");
    }
    vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memory);

    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &count, families.data());
    uint32_t family = count;
    for (uint32_t i = 0; i < count; ++i) {
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            family = i;
            if (families[i].timestampValidBits) {
                break;
            }
        }
    }
    if (family == count) {
        throw std::runtime_error("The device has no graphics queue");
    }
    timestampBits = families[family].timestampValidBits;

    check(vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, nullptr),
          "vkEnumerateDeviceExtensionProperties");
    std::vector<VkExtensionProperties> extensions(count);
    check(vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, extensions.data()),
          "vkEnumerateDeviceExtensionProperties");
    const auto hasExtension = [&](const char* name) {
        return std::any_of(extensions.begin(), extensions.end(), [name](const auto& extension) {
            return std::strcmp(extension.extensionName, name) == 0;
        });
    };
    const char* quadExtension = VK_KHR_SHADER_QUAD_CONTROL_EXTENSION_NAME;
    const char* reconvergence = "VK_KHR_shader_maximal_reconvergence";
    const char* memoryModel = "VK_KHR_vulkan_memory_model";
    const bool hasQuadExtension = hasExtension(quadExtension);
    VkPhysicalDeviceShaderQuadControlFeaturesKHR quadFeatures{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_QUAD_CONTROL_FEATURES_KHR};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                      hasQuadExtension ? &quadFeatures : nullptr};
    vkGetPhysicalDeviceFeatures2(physicalDevice, &features);
    constexpr auto requiredOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_QUAD_BIT;
    const bool hasFragmentQuads = (subgroup.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT) &&
            (subgroup.supportedOperations & requiredOperations) == requiredOperations;
    const bool apiHasMemoryModel = apiVersion >= VK_API_VERSION_1_2;
    const bool dependencies = hasExtension(reconvergence) &&
            (apiHasMemoryModel || hasExtension(memoryModel));
    const bool hasFullQuads = hasFragmentQuads && hasQuadExtension &&
            quadFeatures.shaderQuadControl && dependencies;
    if (opts.useStamp) {
        mode = Mode::Stamp;
    } else if (!opts.baselineOnly && hasFragmentQuads) {
        mode = !opts.forceCore && hasFullQuads ? Mode::FullQuads : Mode::CoreQuads;
    }
    std::cout << "device=" << properties.deviceName << " vendor=0x" << std::hex
              << properties.vendorID << " device_id=0x" << properties.deviceID
              << " driver=0x" << properties.driverVersion << std::dec
              << " vulkan=" << VK_VERSION_MAJOR(apiVersion) << '.' << VK_VERSION_MINOR(apiVersion)
              << " type=" << properties.deviceType << " subgroup_size=" << subgroup.subgroupSize
              << " fragment_basic_quad=" << hasFragmentQuads
              << " quad_control_extension=" << hasQuadExtension
              << " shader_quad_control=" << quadFeatures.shaderQuadControl
              << " quad_control_dependencies=" << dependencies
              << " timestamp_valid_bits=" << timestampBits
              << " timestamp_period_ns=" << properties.limits.timestampPeriod
              << " mode=" << modeName() << " method=" << (opts.useStamp ? "scratch-seed" : pilot ? "conditional-pilot" : "two-scissors")
              << " load_scratch=" << loadScratch << " measure_shared=" << measureShared << '\n';
    if (opts.requireShared && mode == Mode::Baseline) {
        throw std::runtime_error("Final-pass sharing is required and unavailable");
    }

    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(physicalDevice, colorFormat, &format);
    constexpr auto formatFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    if ((format.optimalTilingFeatures & formatFeatures) != formatFeatures) {
        throw std::runtime_error("RGBA8 optimal-tiling sampling, rendering, or transfer unsupported");
    }

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queueInfo.queueFamilyIndex = family;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;
    std::vector<const char*> enabled;
    VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    if (mode == Mode::FullQuads) {
        enabled = {quadExtension, reconvergence};
        if (!apiHasMemoryModel) {
            enabled.push_back(memoryModel);
        }
        deviceInfo.pNext = &quadFeatures;
    }
    deviceInfo.enabledExtensionCount = enabled.size();
    deviceInfo.ppEnabledExtensionNames = enabled.data();
    check(vkCreateDevice(physicalDevice, &deviceInfo, nullptr, &device), "vkCreateDevice");
    vkGetDeviceQueue(device, family, 0, &queue);

    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = family;
    check(vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool), "vkCreateCommandPool");

    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    check(vkCreateFence(device, &fenceInfo, nullptr, &fence), "vkCreateFence");
    if (timestampBits) {
        VkQueryPoolCreateInfo queries{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        queries.queryType = VK_QUERY_TYPE_TIMESTAMP;
        queries.queryCount = 2;
        check(vkCreateQueryPool(device, &queries, nullptr, &queryPool), "vkCreateQueryPool");
    }
}

VkShaderModule Replay::shader(const std::string& file) {
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size < 20 || size % 4) {
        throw std::runtime_error("Cannot read SPIR-V file " + file);
    }
    std::vector<uint32_t> words(size / sizeof(uint32_t));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(words.data()), size) || words[0] != 0x07230203) {
        throw std::runtime_error("Invalid SPIR-V file " + file);
    }
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = size;
    info.pCode = words.data();
    VkShaderModule result{};
    check(vkCreateShaderModule(device, &info, nullptr, &result), "vkCreateShaderModule");
    return result;
}

VkPipeline Replay::pipeline(VkShaderModule vertex, VkShaderModule fragment) {
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
         VK_SHADER_STAGE_VERTEX_BIT, vertex, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
         VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", nullptr},
    };
    VkPipelineVertexInputStateCreateInfo input{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo sample{
            VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    sample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
            VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    const std::array dynamicStates{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = dynamicStates.size();
    dynamic.pDynamicStates = dynamicStates.data();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &sample;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = pipelineLayout;
    info.renderPass = pass;
    VkPipeline result{};
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &result),
          "vkCreateGraphicsPipelines");
    return result;
}

void Replay::initializeGraphics(const std::string& directory) {
    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check(vkCreateSampler(device, &samplerInfo, nullptr, &sampler), "vkCreateSampler");

    if (mode == Mode::Stamp) {
        samplerInfo.magFilter = VK_FILTER_NEAREST;
        samplerInfo.minFilter = VK_FILTER_NEAREST;
        check(vkCreateSampler(device, &samplerInfo, nullptr, &nearestSampler), "vkCreateSampler stamp");
    }

    std::array<VkDescriptorSetLayoutBinding, 3> bindings{};
    const uint32_t bindingsPerSet = exactReplay ? 3 : 1;
    for (uint32_t i = 0; i < bindingsPerSet; ++i) {
        bindings[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                       1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    }
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = bindingsPerSet;
    setInfo.pBindings = bindings.data();
    check(vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &setLayout),
          "vkCreateDescriptorSetLayout");
    const uint32_t setCount = exactReplay ? 8u : mode == Mode::Stamp ? 2u : 1u;
    VkDescriptorPoolSize descriptorSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                        setCount * bindingsPerSet};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pool.maxSets = setCount;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &descriptorSize;
    check(vkCreateDescriptorPool(device, &pool, nullptr, &descriptors), "vkCreateDescriptorPool");
    VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Geometry)};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &setLayout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    check(vkCreatePipelineLayout(device, &layout, nullptr, &pipelineLayout), "vkCreatePipelineLayout");

    VkAttachmentDescription description{};
    description.format = colorFormat;
    description.samples = VK_SAMPLE_COUNT_1_BIT;
    description.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    description.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    description.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    description.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    description.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    description.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    VkRenderPassCreateInfo renderPass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    renderPass.attachmentCount = 1;
    renderPass.pAttachments = &description;
    renderPass.subpassCount = 1;
    renderPass.pSubpasses = &subpass;
    check(vkCreateRenderPass(device, &renderPass, nullptr, &pass), "vkCreateRenderPass");
    if (damageReplay || exactReplay) {
        description.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        check(vkCreateRenderPass(device, &renderPass, nullptr, &loadPass), "vkCreateRenderPass load");
    }

    if (mode == Mode::Stamp) {
        description.loadOp = loadScratch ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        check(vkCreateRenderPass(device, &renderPass, nullptr, &scratchPass), "vkCreateRenderPass stamp");
    }

    const auto vertex = shader(directory + "/fullscreen.vert.spv");
    const auto create = [&](const std::string& name, VkPipeline& result) {
        const auto fragment = shader(directory + "/" + name + ".frag.spv");
        try {
            result = pipeline(vertex, fragment);
        } catch (...) {
            vkDestroyShaderModule(device, fragment, nullptr);
            throw;
        }
        vkDestroyShaderModule(device, fragment, nullptr);
    };
    try {
        create("baseline", baseline);
        if (exactReplay) {
            create("copy-input", copyInput);
            create("reduce-input", reduceInput);
            create("reduce-mask", reduceMask);
            create("exact-final", exactFinal);
        }
        if (mode == Mode::Stamp) {
            create("stamp-copy", stampCopy);
        } else if (mode != Mode::Baseline) {
            const auto name = std::string(modeName());
            if (pilot) {
                create(name, shared);
                create(name + "-tagged", instrumented);
            } else {
                create(name + "-tail-x", shared);
                create(name + "-tail-x-tagged", instrumented);
                create(name + "-tail-y", sharedY);
                create(name + "-tail-y-tagged", instrumentedY);
            }
        }
    } catch (...) {
        vkDestroyShaderModule(device, vertex, nullptr);
        throw;
    }
    vkDestroyShaderModule(device, vertex, nullptr);
}

void Replay::initialize(const Options& opts) {
    pilot = opts.pilot;
    damageReplay = opts.damage;
    exactReplay = opts.exact;
    exactStamp = opts.exactStamp;
    exactOrderSeed = opts.exactOrderSeed;
    recordCost = opts.recordCost;
    loadScratch = opts.loadScratch || opts.damage || opts.exact;
    requireShared = opts.requireShared;
    measureShared = opts.measureShared;
    initializeDevice(opts);
    initializeGraphics(opts.shaders);
}

uint32_t Replay::memoryType(uint32_t mask, VkMemoryPropertyFlags required,
                            VkMemoryPropertyFlags preferred) {
    auto fallback = memory.memoryTypeCount;
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        const auto flags = memory.memoryTypes[i].propertyFlags;
        if ((mask & (1u << i)) && (flags & required) == required) {
            if ((flags & preferred) == preferred) {
                return i;
            }
            fallback = i;
        }
    }
    if (fallback == memory.memoryTypeCount) {
        throw std::runtime_error("Vulkan memory type unavailable");
    }
    return fallback;
}

void Replay::createImage(Image& image, VkExtent2D extent, VkImageUsageFlags usage) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = colorFormat;
    info.extent = {extent.width, extent.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    check(vkCreateImage(device, &info, nullptr, &image.image), "vkCreateImage");
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(device, image.image, &requirements);
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryType(requirements.memoryTypeBits, 0,
                                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkAllocateMemory(device, &allocation, nullptr, &image.memory), "vkAllocateMemory image");
    check(vkBindImageMemory(device, image.image, image.memory, 0), "vkBindImageMemory");
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = image.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = colorFormat;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check(vkCreateImageView(device, &view, nullptr, &image.view), "vkCreateImageView");
}

void Replay::createBuffer(Buffer& buffer, VkDeviceSize bytes) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = bytes;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    check(vkCreateBuffer(device, &info, nullptr, &buffer.buffer), "vkCreateBuffer");
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, buffer.buffer, &requirements);
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryType(requirements.memoryTypeBits,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    buffer.coherent = memory.memoryTypes[allocation.memoryTypeIndex].propertyFlags &
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    check(vkAllocateMemory(device, &allocation, nullptr, &buffer.memory), "vkAllocateMemory buffer");
    check(vkBindBufferMemory(device, buffer.buffer, buffer.memory, 0), "vkBindBufferMemory");
}

void imageBarrier(VkCommandBuffer command, VkImage image, VkImageLayout from, VkImageLayout to,
                  VkPipelineStageFlags before, VkPipelineStageFlags after,
                  VkAccessFlags sourceAccess, VkAccessFlags targetAccess) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcAccessMask = sourceAccess;
    barrier.dstAccessMask = targetAccess;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command, before, after, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

VkBufferImageCopy fullCopy(VkExtent2D extent) {
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {extent.width, extent.height, 1};
    return copy;
}

void Replay::begin(VkCommandBuffer command) {
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(command, &info), "vkBeginCommandBuffer");
}

void Replay::submit(VkCommandBuffer command) {
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &command;
    check(vkResetFences(device, 1, &fence), "vkResetFences");
    check(vkQueueSubmit(queue, 1, &info, fence), "vkQueueSubmit");
    const auto result = vkWaitForFences(device, 1, &fence, VK_TRUE, fenceTimeout);
    if (result == VK_TIMEOUT) {
        vkDeviceWaitIdle(device);
    }
    check(result, "vkWaitForFences");
}

void Replay::prepare(Target& target, const Case& test) {
    createImage(target.source, test.source,
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    createImage(target.color, test.output,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                        (exactReplay ? VK_IMAGE_USAGE_SAMPLED_BIT : 0));
    if (mode == Mode::Stamp && stampRegions(test).seed.extent.width) {
        auto usage = VkImageUsageFlags(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        if (loadScratch) {
            usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        }
        createImage(target.scratch, test.output, usage);
    }
    const VkDeviceSize sourceBytes = VkDeviceSize(test.source.width) * test.source.height * 4;
    createBuffer(target.staging, std::max(sourceBytes, test.byteCount()));

    VkFramebufferCreateInfo frame{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    frame.renderPass = pass;
    frame.attachmentCount = 1;
    frame.pAttachments = &target.color.view;
    frame.width = test.output.width;
    frame.height = test.output.height;
    frame.layers = 1;
    check(vkCreateFramebuffer(device, &frame, nullptr, &target.framebuffer), "vkCreateFramebuffer");
    VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set.descriptorPool = descriptors;
    set.descriptorSetCount = 1;
    set.pSetLayouts = &setLayout;
    check(vkAllocateDescriptorSets(device, &set, &target.descriptor), "vkAllocateDescriptorSets");
    VkDescriptorImageInfo image{sampler, target.source.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = target.descriptor;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    if (target.scratch.image) {
        frame.renderPass = scratchPass;
        frame.pAttachments = &target.scratch.view;
        check(vkCreateFramebuffer(device, &frame, nullptr, &target.scratchFramebuffer),
              "vkCreateFramebuffer stamp");
        check(vkAllocateDescriptorSets(device, &set, &target.scratchDescriptor),
              "vkAllocateDescriptorSets stamp");
        image = {nearestSampler, target.scratch.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        write.dstSet = target.scratchDescriptor;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }
    VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command.commandPool = commandPool;
    command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command.commandBufferCount = 1;
    check(vkAllocateCommandBuffers(device, &command, &target.command), "vkAllocateCommandBuffers");

    begin(target.command);
    imageBarrier(target.command, target.color.image, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    if (target.scratch.image && loadScratch) {
        imageBarrier(target.command, target.scratch.image, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        const VkClearColorValue clear{};
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(target.command, target.scratch.image,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
        imageBarrier(target.command, target.scratch.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_ACCESS_SHADER_READ_BIT);
    } else if (target.scratch.image) {
        imageBarrier(target.command, target.scratch.image, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_ACCESS_SHADER_READ_BIT);
    }
    check(vkEndCommandBuffer(target.command), "vkEndCommandBuffer initialize targets");
    submit(target.command);
    upload(target, test, VK_IMAGE_LAYOUT_UNDEFINED);
}

VkExtent2D comparisonExtent(const Case& test) {
    return {std::min(test.source.width, test.logicalInput.width + 2),
            std::min(test.source.height, test.logicalInput.height + 2)};
}

VkExtent2D reduceExtent(VkExtent2D input) {
    return {(input.width + 3) / 4, (input.height + 3) / 4};
}

unsigned lastMaskIndex(VkExtent2D input) {
    unsigned result = 0;
    for (auto extent = reduceExtent(input); extent.width > 1 || extent.height > 1;
         extent = reduceExtent(extent)) {
        result ^= 1;
    }
    return result;
}

VkDescriptorSet Replay::imageSet(std::initializer_list<VkDescriptorImageInfo> images) {
    VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    setInfo.descriptorPool = descriptors;
    setInfo.descriptorSetCount = 1;
    setInfo.pSetLayouts = &setLayout;
    VkDescriptorSet set{};
    check(vkAllocateDescriptorSets(device, &setInfo, &set), "vkAllocateDescriptorSets exact");
    std::array<VkWriteDescriptorSet, 3> writes{};
    for (size_t i = 0; i < images.size(); ++i) {
        auto& write = writes[i];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = i;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = images.begin() + i;
    }
    vkUpdateDescriptorSets(device, images.size(), writes.data(), 0, nullptr);
    return set;
}

VkFramebuffer Replay::framebuffer(const Image& image, VkExtent2D size) {
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = pass;
    info.attachmentCount = 1;
    info.pAttachments = &image.view;
    info.width = size.width;
    info.height = size.height;
    info.layers = 1;
    VkFramebuffer result{};
    check(vkCreateFramebuffer(device, &info, nullptr, &result), "vkCreateFramebuffer exact");
    return result;
}

void Replay::prepareExact(Target& target, const Case& test) {
    target.exact = std::make_unique<ExactResources>();
    auto& exact = *target.exact;
    constexpr auto readWriteImage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    constexpr auto shaderLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    createImage(exact.priorInput, test.source,
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    createImage(exact.priorLag, test.output, readWriteImage);
    exact.priorLagFramebuffer = framebuffer(exact.priorLag, test.output);
    for (unsigned i = 0; i < 2; ++i) {
        const auto divisor = 2u << i;
        const auto extent = VkExtent2D{std::max(1u, test.source.width / divisor),
                                       std::max(1u, test.source.height / divisor)};
        exact.maskBackings[i] = extent;
        createImage(exact.masks[i], extent, readWriteImage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        exact.maskFramebuffers[i] = framebuffer(exact.masks[i], extent);
    }
    const auto nearest = [&](const Image& image) {
        return VkDescriptorImageInfo{nearestSampler, image.view, shaderLayout};
    };
    exact.copy = imageSet({nearest(exact.priorInput)});
    exact.compare = imageSet({nearest(target.source), nearest(target.color)});
    for (unsigned i = 0; i < 2; ++i) {
        exact.reduce[i] = imageSet({nearest(exact.masks[i])});
        exact.finish[i] = imageSet({{sampler, target.source.view, shaderLayout},
                                   nearest(exact.priorLag), nearest(exact.masks[i])});
    }

    // Seed the older input and lag. The current input upload and all seed commands are outside
    // the measured interval. In the production layout the older input initially lives in node 1.
    std::swap(target.source, exact.priorInput);
    upload(target, test, VK_IMAGE_LAYOUT_UNDEFINED);
    std::swap(target.source, exact.priorInput);

    begin(target.command);
    imageBarrier(target.command, exact.priorLag.image, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    for (const auto& mask : exact.masks) {
        constexpr auto transferLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        imageBarrier(target.command, mask.image, VK_IMAGE_LAYOUT_UNDEFINED, transferLayout,
                     VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                     0, VK_ACCESS_TRANSFER_WRITE_BIT);
        const VkClearColorValue color{};
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(target.command, mask.image, transferLayout, &color, 1, &range);
        imageBarrier(target.command, mask.image, transferLayout, shaderLayout,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
    check(vkEndCommandBuffer(target.command), "vkEndCommandBuffer initialize exact targets");
    submit(target.command);
    std::swap(target.color, exact.priorLag);
    std::swap(target.framebuffer, exact.priorLagFramebuffer);
    render(target, test, baseline, false);
    std::swap(target.color, exact.priorLag);
    std::swap(target.framebuffer, exact.priorLagFramebuffer);
    begin(target.command);
    imageBarrier(target.command, exact.priorLag.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 shaderLayout, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT);
    check(vkEndCommandBuffer(target.command), "vkEndCommandBuffer seed prior lag");
    submit(target.command);
}

void Replay::recordExact(VkCommandBuffer command, const Target& target, const Case& test) {
    const auto& exact = *target.exact;
    constexpr auto shaderLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    constexpr auto attachmentLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    constexpr auto sampleStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    constexpr auto writeStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;

    const auto shaderRead = [&](const Image& image) {
        imageBarrier(command, image.image, attachmentLayout, shaderLayout, writeStage, sampleStage,
                     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    };
    const auto colorWrite = [&](const Image& image) {
        imageBarrier(command, image.image, shaderLayout, attachmentLayout, sampleStage, writeStage,
                     VK_ACCESS_SHADER_READ_BIT,
                     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
    };
    const auto openPass = [&](VkRenderPass renderPass, VkFramebuffer framebuffer,
                              VkExtent2D renderSize) {
        const VkClearValue clear{};
        VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        info.renderPass = renderPass;
        info.framebuffer = framebuffer;
        info.renderArea = {{0, 0}, renderSize};
        info.clearValueCount = renderPass == pass ? 1 : 0;
        info.pClearValues = &clear;
        vkCmdBeginRenderPass(command, &info, VK_SUBPASS_CONTENTS_INLINE);
    };
    VkPipeline boundPipeline{};
    const auto draw = [&](VkRect2D scissor, VkPipeline pipeline, VkDescriptorSet descriptor,
                          const void* push, uint32_t pushSize) {
        vkCmdSetScissor(command, 0, 1, &scissor);
        if (boundPipeline != pipeline) {
            vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            boundPipeline = pipeline;
        }
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
                                0, 1, &descriptor, 0, nullptr);
        if (pushSize) {
            vkCmdPushConstants(command, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               pushSize, push);
        }
        vkCmdDraw(command, 3, 1, 0, 0);
    };

    const VkExtent2D compared = comparisonExtent(test);
    openPass(loadPass, target.framebuffer, test.output);
    draw({{0, 0}, compared}, copyInput, exact.copy, nullptr, 0);
    vkCmdEndRenderPass(command);
    shaderRead(target.color);

    unsigned index = 0;
    auto inputSize = compared;
    auto nextSize = reduceExtent(inputSize);
    bool first = true;
    for (;;) {
        colorWrite(exact.masks[index]);
        openPass(loadPass, exact.maskFramebuffers[index], exact.maskBackings[index]);
        draw({{0, 0}, nextSize}, first ? reduceInput : reduceMask,
             first ? exact.compare : exact.reduce[index ^ 1], &inputSize, sizeof(inputSize));
        vkCmdEndRenderPass(command);
        shaderRead(exact.masks[index]);
        if (nextSize.width == 1 && nextSize.height == 1) {
            break;
        }
        first = false;
        index ^= 1;
        inputSize = nextSize;
        nextSize = reduceExtent(inputSize);
    }

    const auto stamp = exactStamp ? stampRegions(test) : StampRegions{};
    const bool useStamp = stamp.seed.extent.width && stamp.seed.extent.height;
    if (useStamp) {
        imageBarrier(command, target.scratch.image, shaderLayout, attachmentLayout,
                     sampleStage, writeStage, VK_ACCESS_SHADER_READ_BIT,
                     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
        openPass(scratchPass, target.scratchFramebuffer, test.output);
        draw(stamp.seed, baseline, target.descriptor, &test.geometry, sizeof(test.geometry));
        vkCmdEndRenderPass(command);
        shaderRead(target.scratch);
    }

    colorWrite(target.color);
    openPass(pass, target.framebuffer, test.output);
    if (useStamp) {
        draw(stamp.tail, stampCopy, target.scratchDescriptor, stamp.edge.data(), sizeof(stamp.edge));
    }
    draw(useStamp ? stamp.interior : test.draw, exactFinal, exact.finish[index], &test.geometry,
         sizeof(test.geometry));
    vkCmdEndRenderPass(command);
}

void Replay::upload(const Target& target, const Case& test, VkImageLayout oldLayout,
                    const std::vector<uint8_t>* sourceOverride) {
    const auto generated = sourceOverride ? std::vector<uint8_t>{} : sourcePixels(test);
    const auto& pixels = sourceOverride ? *sourceOverride : generated;
    void* mapping = nullptr;
    const VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr,
                                    target.staging.memory, 0, VK_WHOLE_SIZE};
    check(vkMapMemory(device, target.staging.memory, 0, VK_WHOLE_SIZE, 0, &mapping),
          "vkMapMemory upload");
    std::memcpy(mapping, pixels.data(), pixels.size());
    const auto flush = target.staging.coherent ? VK_SUCCESS :
            vkFlushMappedMemoryRanges(device, 1, &range);
    vkUnmapMemory(device, target.staging.memory);
    check(flush, "vkFlushMappedMemoryRanges");

    begin(target.command);
    const bool replacing = oldLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    imageBarrier(target.command, target.source.image, oldLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 replacing ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, replacing ? VK_ACCESS_SHADER_READ_BIT : 0,
                 VK_ACCESS_TRANSFER_WRITE_BIT);
    const auto copy = fullCopy(test.source);
    vkCmdCopyBufferToImage(target.command, target.staging.buffer, target.source.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    imageBarrier(target.command, target.source.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT);
    check(vkEndCommandBuffer(target.command), "vkEndCommandBuffer upload");
    submit(target.command);
}

double threadCpuMicroseconds() {
    timespec now{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now) != 0) {
        throw std::runtime_error("CLOCK_THREAD_CPUTIME_ID unavailable");
    }
    return double(now.tv_sec) * 1'000'000.0 + double(now.tv_nsec) / 1000.0;
}

Sample Replay::render(const Target& target, const Case& test, VkPipeline chosen, bool timed,
                      const StampRegions* stamp, const VkRect2D* damage) {
    const bool recordOnly = recordCost && timed;
    const auto beginCpu = recordOnly ? std::clock_t{} : std::clock();
    const auto beginRecord = recordOnly ? threadCpuMicroseconds() : 0;
    const auto command = target.command;
    begin(command);
    imageBarrier(command, target.color.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                         ((damage || (chosen == exactFinal && exactReplay)) ?
                                  VK_ACCESS_COLOR_ATTACHMENT_READ_BIT : 0));
    if (timed && !recordOnly && queryPool) {
        vkCmdResetQueryPool(command, queryPool, 0, 2);
        vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queryPool, 0);
    }

    const auto draw = [&](VkPipeline pipeline, VkDescriptorSet descriptor, const VkRect2D& scissor,
                          uint32_t pushSize, const void* push) {
        if (!scissor.extent.width || !scissor.extent.height) {
            return;
        }
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdSetScissor(command, 0, 1, &scissor);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
                                0, 1, &descriptor, 0, nullptr);
        vkCmdPushConstants(command, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, pushSize, push);
        vkCmdDraw(command, 3, 1, 0, 0);
    };
    const VkViewport viewport{0, 0, float(test.output.width), float(test.output.height), 0, 1};
    vkCmdSetViewport(command, 0, 1, &viewport);
    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    if (chosen == exactFinal && exactReplay) {
        recordExact(command, target, test);
    } else {
        if (stamp) {
            VkAccessFlags scratchAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            if (loadScratch) {
                scratchAccess |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
            }
            imageBarrier(command, target.scratch.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_SHADER_READ_BIT,
                         scratchAccess);
            info.renderPass = scratchPass;
            info.framebuffer = target.scratchFramebuffer;
            info.renderArea = loadScratch ? VkRect2D{{0, 0}, test.output} : stamp->seed;
            vkCmdBeginRenderPass(command, &info, VK_SUBPASS_CONTENTS_INLINE);
            draw(baseline, target.descriptor, stamp->seed, sizeof(test.geometry), &test.geometry);
            vkCmdEndRenderPass(command);
            imageBarrier(command, target.scratch.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        }

        const VkClearValue clear{};
        info.renderPass = damage ? loadPass : pass;
        info.framebuffer = target.framebuffer;
        info.renderArea = {{0, 0}, test.output};
        info.clearValueCount = damage ? 0 : 1;
        info.pClearValues = &clear;
        vkCmdBeginRenderPass(command, &info, VK_SUBPASS_CONTENTS_INLINE);

        const auto blur = [&](VkPipeline pipeline, const VkRect2D& scissor) {
            draw(pipeline, target.descriptor, scissor, sizeof(test.geometry), &test.geometry);
        };
        if (stamp) {
            draw(stampCopy, target.scratchDescriptor, stamp->tail, sizeof(stamp->edge), stamp->edge.data());
            blur(baseline, stamp->interior);
        } else if (pilot || chosen == baseline) {
            blur(chosen, damage ? *damage : test.draw);
        } else {
            const auto split = tailStart(test);
            auto head = test.draw;
            auto tail = test.draw;
            if (test.geometry.axis) {
                head.extent.height = split - head.offset.y;
                tail.offset.y = split;
                tail.extent.height -= head.extent.height;
                chosen = chosen == instrumented ? instrumentedY : sharedY;
            } else {
                head.extent.width = split - head.offset.x;
                tail.offset.x = split;
                tail.extent.width -= head.extent.width;
            }
            blur(baseline, head);
            blur(chosen, tail);
        }
        vkCmdEndRenderPass(command);
    }
    if (timed && !recordOnly && queryPool) {
        vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queryPool, 1);
    }
    check(vkEndCommandBuffer(command), "vkEndCommandBuffer draw");
    if (recordOnly) {
        return {0, 0, 0, threadCpuMicroseconds() - beginRecord};
    }
    const auto beginSubmit = std::chrono::steady_clock::now();
    submit(command);
    const auto elapsed = std::chrono::steady_clock::now() - beginSubmit;
    const auto endCpu = std::clock();
    const auto processUs = beginCpu == std::clock_t(-1) || endCpu == std::clock_t(-1) ? -1.0 :
            (double(endCpu) - double(beginCpu)) * 1'000'000.0 / CLOCKS_PER_SEC;
    Sample result{std::chrono::duration<double, std::micro>(elapsed).count(), processUs, -1.0};
    if (timed && !recordOnly && queryPool) {
        uint64_t ticks[2]{};
        check(vkGetQueryPoolResults(device, queryPool, 0, 2, sizeof(ticks), ticks,
                                    sizeof(ticks[0]), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
              "vkGetQueryPoolResults");
        const uint64_t mask = timestampBits == 64 ? std::numeric_limits<uint64_t>::max() :
                (uint64_t(1) << timestampBits) - 1;
        result.gpuMicroseconds = double((ticks[1] - ticks[0]) & mask) *
                properties.limits.timestampPeriod / 1000.0;
    }
    return result;
}

std::vector<uint8_t> Replay::read(const Target& target, const Case& test, const Image* mask) {
    const auto& image = mask ? *mask : target.color;
    const auto layout = mask ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL :
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const auto stage = mask ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT :
                              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const auto access = mask ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    const auto command = target.command;
    begin(command);
    imageBarrier(command, image.image, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stage,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, access, VK_ACCESS_TRANSFER_READ_BIT);
    const auto copy = fullCopy(mask ? VkExtent2D{1, 1} : test.output);
    vkCmdCopyImageToBuffer(command, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           target.staging.buffer, 1, &copy);
    imageBarrier(command, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, stage, VK_ACCESS_TRANSFER_READ_BIT, access);
    VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = target.staging.buffer;
    barrier.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 0, nullptr, 1, &barrier, 0, nullptr);
    check(vkEndCommandBuffer(command), "vkEndCommandBuffer readback");
    submit(command);
    std::vector<uint8_t> bytes(mask ? 4 : test.byteCount());
    void* mapping = nullptr;
    const VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr,
                                    target.staging.memory, 0, VK_WHOLE_SIZE};
    check(vkMapMemory(device, target.staging.memory, 0, VK_WHOLE_SIZE, 0, &mapping),
          "vkMapMemory readback");
    const auto invalidate = target.staging.coherent ? VK_SUCCESS :
            vkInvalidateMappedMemoryRanges(device, 1, &range);
    if (invalidate == VK_SUCCESS) {
        std::memcpy(bytes.data(), mapping, bytes.size());
    }
    vkUnmapMemory(device, target.staging.memory);
    check(invalidate, "vkInvalidateMappedMemoryRanges");
    return bytes;
}

double percentile(std::vector<double> values, double fraction) {
    std::sort(values.begin(), values.end());
    const auto index = fraction * (values.size() - 1);
    const auto lower = size_t(index);
    const auto upper = std::min(lower + 1, values.size() - 1);
    return values[lower] + (values[upper] - values[lower]) * (index - lower);
}

void stats(const char* key, const std::vector<double>& values) {
    std::cout << ' ' << key << '=';
    if (values.front() < 0) {
        std::cout << "unavailable";
    } else {
        std::cout << percentile(values, 0.5) << " (p10=" << percentile(values, 0.1)
                  << " p90=" << percentile(values, 0.9) << ')';
    }
}

bool Replay::run(const Case& test, unsigned samples, std::ostream* csv) {
    Target target(*this);
    prepare(target, test);
    const auto draw = test.draw;
    const auto geometry = test.geometry;
    const uint32_t axisExtent = geometry.axis == 0 ? draw.extent.width : draw.extent.height;
    const int32_t axisOffset = geometry.axis == 0 ? draw.offset.x : draw.offset.y;
    // The trailing covered pixel can have a peer one pixel earlier, including at odd edges.
    const float lastQuadMinimum = float(axisOffset) + float(axisExtent) - 1.5f;
    const bool hasWork = pilot ?
            (geometry.radius > 0.0f && geometry.inverseScale > 0.0f &&
             (lastQuadMinimum - geometry.radius) * geometry.inverseScale >=
             geometry.bounds[geometry.axis + 2] + 1.0f) :
            tailStart(test) < axisOffset + axisExtent;
    const auto selected = shared && hasWork && measureShared ? shared : baseline;
    const auto stamp = mode == Mode::Stamp ? stampRegions(test) : StampRegions{};
    const auto* stampDraw = stamp.seed.extent.width ? &stamp : nullptr;
    const bool sharingTimed = (measureShared && stampDraw) || selected != baseline;
    const bool jitterControl = measureShared && !sharingTimed && test.timing;
    const unsigned variants = sharingTimed || jitterControl ? 2 : 1;
    const std::string timingVariant = jitterControl ? "baseline-repeat" : variantName();

    render(target, test, baseline, false);
    const auto reference = read(target, test);
    render(target, test, shared ? shared : baseline, false, stampDraw);
    const auto candidate = read(target, test);
    size_t changedBytes = 0;
    unsigned maxError = 0;
    size_t firstMismatch = reference.size();
    unsigned firstReference = 0;
    unsigned firstCandidate = 0;
    unsigned mismatchFrame = 0;
    const auto compare = [&](const auto& before, const auto& after, unsigned frame) {
        for (size_t i = 0; i < before.size(); ++i) {
            const auto difference = unsigned(std::abs(int(before[i]) - int(after[i])));
            if (difference) {
                if (!changedBytes) {
                    firstMismatch = i;
                    firstReference = before[i];
                    firstCandidate = after[i];
                    mismatchFrame = frame;
                }
                ++changedBytes;
                maxError = std::max(maxError, difference);
            }
        }
    };
    compare(reference, candidate, 1);
    size_t badCoverage = 0;
    for (size_t i = 3; i < reference.size(); i += 4) {
        const auto x = (i / 4) % test.output.width;
        const auto y = (i / 4) / test.output.width;
        const bool inside = x >= size_t(draw.offset.x) && y >= size_t(draw.offset.y) &&
                x < size_t(draw.offset.x) + draw.extent.width &&
                y < size_t(draw.offset.y) + draw.extent.height;
        badCoverage += reference[i] != (inside ? 255 : 0);
    }

    size_t changedInputBytes = 0;
    size_t comparedBytes = reference.size();
    if (stampDraw) {
        auto nextFrame = test;
        nextFrame.pattern = (test.pattern + 1) % 4;
        upload(target, nextFrame, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        render(target, nextFrame, baseline, false);
        const auto nextReference = read(target, nextFrame);
        render(target, nextFrame, baseline, false, stampDraw);
        const auto nextCandidate = read(target, nextFrame);
        compare(nextReference, nextCandidate, 2);
        for (size_t i = 0; i < nextReference.size(); ++i) {
            changedInputBytes += nextReference[i] != reference[i];
        }
        comparedBytes += nextReference.size();
    }

    size_t activePixels = 0;
    size_t invalidTags = 0;
    if (instrumented) {
        render(target, test, instrumented, false);
        const auto tags = read(target, test);
        for (size_t i = 0; i < tags.size(); i += 4) {
            const bool tagged = reference[i + 3] == 255 && (tags[i + 3] == 127 || tags[i + 3] == 128);
            activePixels += tagged;
            invalidTags += (!tagged && tags[i + 3] != reference[i + 3]) ||
                    !std::equal(tags.begin() + i, tags.begin() + i + 3, reference.begin() + i);
        }
    }

    std::cout << test.label << " output=" << test.output.width << 'x' << test.output.height
              << " source=" << test.source.width << 'x' << test.source.height
              << " radius=" << test.geometry.radius << " compared_rgba8_bytes=" << comparedBytes
              << " changed_bytes=" << changedBytes << " max_byte_error=" << maxError
              << " bad_coverage_pixels=" << badCoverage << " shared_branch_pixels=" << activePixels
              << " invalid_tag_pixels=" << invalidTags
              << " compared=" << (shared || stampDraw ? variantName() : "baseline-repeat")
              << " selected=" << (sharingTimed ? variantName() : "baseline")
              << " stamp_texels=" << uint64_t(stamp.seed.extent.width) * stamp.seed.extent.height
              << " reused_texels=" << uint64_t(stamp.tail.extent.width) * stamp.tail.extent.height
              << " changed_input_bytes=" << changedInputBytes;
    if (changedBytes) {
        std::cout << " first_byte=(" << firstMismatch / 4 % test.output.width << ','
                  << firstMismatch / 4 / test.output.width << ',' << firstMismatch % 4 << ')'
                  << " first_frame=" << mismatchFrame << " first_reference=" << firstReference
                  << " first_candidate=" << firstCandidate;
    }
    const bool expectedPaddedCase = test.label == "1344x2992-portrait-r60" ||
            test.label == "2992x1344-landscape-r60";
    const bool expectedFallback = test.label == "2992x2992-dense-r60" ||
            test.label == "zero-radius-fallback" || test.label == "small-square-fallback";
    const bool unexpectedSharing = (requireShared && expectedPaddedCase && !stampDraw && !activePixels) ||
            (expectedFallback && (stampDraw || (shared && hasWork)));
    const bool passed = !changedBytes && !badCoverage && !invalidTags && !unexpectedSharing &&
            (!instrumented || !hasWork || activePixels > 0) &&
            (!stampDraw || changedInputBytes > 0);
    if (unexpectedSharing) {
        std::cout << " sharing_expectation=FAIL";
    }
    std::cout << " result=" << (passed ? "PASS" : "FAIL") << '\n';
    if (!test.timing || !samples || !passed) {
        return passed;
    }

    // Keep timed inputs identical across candidate modes.
    if (stampDraw) {
        upload(target, test, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    for (unsigned i = 0; i < 6; ++i) {
        render(target, test, baseline, true);
        if (variants == 2) {
            render(target, test, selected, true, stampDraw);
        }
    }
    std::array<std::vector<double>, 2> host;
    std::array<std::vector<double>, 2> process;
    std::array<std::vector<double>, 2> gpu;
    std::vector<bool> sharedFirst(samples);
    std::fill(sharedFirst.begin(), sharedFirst.begin() + samples / 2, true);
    std::mt19937 random(0x5A17);
    std::shuffle(sharedFirst.begin(), sharedFirst.end(), random);
    for (unsigned pair = 0; pair < samples; ++pair) {
        const auto order = sharedFirst[pair] ? std::array{1u, 0u} : std::array{0u, 1u};
        for (unsigned i = 0; i < variants; ++i) {
            const auto index = variants == 1 ? 0u : order[i];
            const auto time = render(target, test, index ? selected : baseline, true, index ? stampDraw : nullptr);
            host[index].push_back(time.hostMicroseconds);
            process[index].push_back(time.processMicroseconds);
            gpu[index].push_back(time.gpuMicroseconds);
            if (csv) {
                *csv << test.label << ',' << pair << ',' << i << ','
                     << (index ? timingVariant : "baseline") << ',' << time.hostMicroseconds << ',';
                if (time.processMicroseconds >= 0) {
                    *csv << time.processMicroseconds;
                }
                *csv << ',';
                if (timestampBits) {
                    *csv << time.gpuMicroseconds;
                }
                *csv << '\n';
            }
        }
    }
    for (unsigned i = 0; i < variants; ++i) {
        std::cout << test.label << " timing=" << (i ? timingVariant : "baseline")
                  << " samples=" << samples;
        stats("host_submit_to_fence_us", host[i]);
        stats("process_cpu_record_to_fence_us", process[i]);
        stats(properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? "software_device_timestamp_us" :
              "gpu_timestamp_us", gpu[i]);
        std::cout << '\n';
    }
    return passed;
}

uint64_t area(VkRect2D rect) {
    return uint64_t(rect.extent.width) * rect.extent.height;
}

// Calculate a conservative footprint for this isolated final shader. The input
// rectangle already identifies changed texels after the preceding blur stages.
VkRect2D damageScissor(const Case& test, VkRect2D changed) {
    VkRect2D result{};
    int32_t* offset[] = {&result.offset.x, &result.offset.y};
    uint32_t* extent[] = {&result.extent.width, &result.extent.height};
    const int32_t low[] = {test.draw.offset.x, test.draw.offset.y};
    const int32_t high[] = {low[0] + int32_t(test.draw.extent.width),
                            low[1] + int32_t(test.draw.extent.height)};
    const int32_t from[] = {changed.offset.x, changed.offset.y};
    const int32_t to[] = {from[0] + int32_t(changed.extent.width),
                          from[1] + int32_t(changed.extent.height)};
    const double scale = 1.0f / test.geometry.inverseScale;
    for (int i = 0; i < 2; ++i) {
        // Invert the half-texel inset to recover the final stage's logical
        // source clamp. Apply the Android last-hop bounds to this stage only.
        const auto clampLo = int32_t(std::floor(test.geometry.bounds[i]));
        const auto clampHi = int32_t(std::ceil(test.geometry.bounds[i + 2]));
        const auto dirtyLo = std::max(from[i], clampLo);
        const auto dirtyHi = std::min(to[i], clampHi);
        if (dirtyLo >= dirtyHi) {
            return {};
        }
        const double first = dirtyLo <= clampLo + 1 ? low[i] :
                std::floor((dirtyLo - 2.0) * scale - test.geometry.radius - 1.0);
        const double last = dirtyHi >= clampHi - 1 ? high[i] :
                std::ceil((dirtyHi + 2.0) * scale + test.geometry.radius + 1.0);
        *offset[i] = int32_t(std::clamp(first, double(low[i]), double(high[i])));
        *extent[i] = uint32_t(std::clamp(last, double(*offset[i]), double(high[i])) - *offset[i]);
    }
    return result;
}

bool Replay::runDamage(const Case& test, VkRect2D changedSource, bool expectPartial,
                       unsigned samples, const std::string& fault, std::ostream* csv) {
    Target target(*this);
    prepare(target, test);
    constexpr auto shaderLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const auto before = sourcePixels(test);
    auto after = before;
    const bool unchanged = !area(changedSource);
    if (!unchanged) {
        for (uint32_t y = 0; y < changedSource.extent.height; ++y) {
            for (uint32_t x = 0; x < changedSource.extent.width; ++x) {
                const auto index = (size_t(y + changedSource.offset.y) * test.source.width +
                                    x + changedSource.offset.x) * 4;
                for (unsigned channel = 0; channel < 3; ++channel) {
                    after[index + channel] ^= 0xff;
                }
            }
        }
    }
    auto scissor = unchanged ? VkRect2D{} : damageScissor(test, changedSource);
    const auto fullArea = area(test.draw);
    const auto partialArea = area(scissor);
    const bool partial = partialArea && partialArea <= fullArea / 4 &&
            fullArea - partialArea >= 4096;
    if (expectPartial != partial) {
        std::cout << test.label << " unexpected damage eligibility: area=" << partialArea
                  << " full=" << fullArea << " result=FAIL\n";
        return false;
    }
    if (partial && fault == "clip-padding") {
        if (test.geometry.axis == 0) {
            const auto limit = uint32_t(std::max(scissor.offset.x,
                                                int32_t(test.logicalOutput.width)));
            scissor.extent.width = std::min(scissor.extent.width, limit - scissor.offset.x);
        } else {
            const auto limit = uint32_t(std::max(scissor.offset.y,
                                                int32_t(test.logicalOutput.height)));
            scissor.extent.height = std::min(scissor.extent.height, limit - scissor.offset.y);
        }
    }
    const auto stamp = stampRegions(test);
    const auto* stampDraw = area(stamp.seed) ? &stamp : nullptr;
    const bool reuse = unchanged || (fault == "stale" && partial);
    const char* selection = reuse ? "reuse" : partial ? "partial" : "fallback";
    const auto seedPreviousLag = [&] {
        upload(target, test, shaderLayout, &before);
        render(target, test, baseline, false);
        upload(target, test, shaderLayout, &after);
    };
    render(target, test, baseline, false);
    const auto prior = read(target, test);
    upload(target, test, shaderLayout, &after);
    render(target, test, baseline, false);
    const auto reference = read(target, test);
    render(target, test, baseline, false, stampDraw);
    const auto sharing = read(target, test);

    seedPreviousLag();
    if (!reuse) {
        render(target, test, baseline, false, partial ? nullptr : stampDraw,
               partial ? &scissor : nullptr);
    }
    const auto candidate = read(target, test);
    size_t inputEffects = 0;
    size_t stampDifferences = 0;
    size_t candidateDifferences = 0;
    size_t firstDifference = 0;
    for (size_t i = 0; i < reference.size(); ++i) {
        inputEffects += reference[i] != prior[i];
        stampDifferences += reference[i] != sharing[i];
        if (reference[i] != candidate[i]) {
            if (!candidateDifferences) {
                firstDifference = i;
            }
            ++candidateDifferences;
        }
    }
    const bool passed = !stampDifferences && !candidateDifferences &&
            (unchanged ? inputEffects == 0 : inputEffects > 0);
    std::cout << test.label << " output=" << test.output.width << 'x' << test.output.height
              << " changed_source_texels=" << area(changedSource)
              << " scissor=" << scissor.offset.x << ',' << scissor.offset.y << '+'
              << scissor.extent.width << 'x' << scissor.extent.height
              << " final_fragments=" << (reuse ? 0 : partial ? area(scissor) : fullArea)
              << " stamp_seed_texels=" << area(stamp.seed)
              << " compared_rgba8_bytes=" << 2 * reference.size()
              << " changed_reference_bytes=" << inputEffects
              << " stamp_differing_bytes=" << stampDifferences
              << " candidate_differing_bytes=" << candidateDifferences
              << " mode=" << selection;
    if (candidateDifferences) {
        const auto texel = firstDifference / 4;
        std::cout << " first_mismatch=" << texel % test.output.width << ','
                  << texel / test.output.width << ',' << firstDifference % 4;
    }
    std::cout << " result=" << (passed ? "PASS" : "FAIL") << '\n';
    if (!passed || !samples || !test.timing) {
        return passed;
    }

    const char* modes[] = {"baseline", "stamp", selection};
    const std::array<std::array<unsigned, 3>, 6> orders{{
            {{0, 1, 2}}, {{0, 2, 1}}, {{1, 0, 2}}, {{1, 2, 0}}, {{2, 0, 1}}, {{2, 1, 0}},
    }};
    std::array<std::vector<double>, 3> host, process, timestamps;
    for (int pair = -6; pair < int(samples); ++pair) {
        unsigned order = 0;
        for (unsigned mode : orders[(pair + 6) % orders.size()]) {
            seedPreviousLag();
            const bool submits = mode != 2 || !reuse;
            if (submits) {
                const bool scoped = mode == 2 && partial;
                const auto sample = render(target, test, baseline, true,
                                           mode && !scoped ? stampDraw : nullptr,
                                           scoped ? &scissor : nullptr);
                if (pair >= 0) {
                    host[mode].push_back(sample.hostMicroseconds);
                    process[mode].push_back(sample.processMicroseconds);
                    timestamps[mode].push_back(sample.gpuMicroseconds);
                }
            }
            if (pair >= 0 && csv) {
                *csv << test.label << ',' << pair << ',' << order << ',' << modes[mode] << ',';
                if (submits) {
                    *csv << host[mode].back() << ',' << process[mode].back() << ',';
                    if (timestampBits) {
                        *csv << timestamps[mode].back();
                    }
                } else {
                    *csv << ",,";
                }
                *csv << '\n';
            }
            ++order;
        }
    }
    for (unsigned mode = 0; mode < 3; ++mode) {
        std::cout << test.label << " timing=" << modes[mode] << " samples=" << samples;
        if (host[mode].empty()) {
            std::cout << " submits=0 (no final-pass timing interval)\n";
            continue;
        }
        stats("host_submit_to_fence_us", host[mode]);
        stats("process_cpu_record_to_fence_us", process[mode]);
        stats(properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? "software_device_timestamp_us" :
              "gpu_timestamp_us", timestamps[mode]);
        std::cout << '\n';
    }
    return true;
}

std::vector<Case> cases() {
    // Android's calculateFilterParams uses three levels at UI blur radius 60.
    const float radius60 = 60.0f * 0.57735f * 0.25f;
    const float step60 = std::sqrt((radius60 * radius60 - 10.5f) / 21.0f);
    std::vector<Case> tests{
        setupCase("1344x2992-portrait-r60", {374, 374}, {748, 748}, step60, 0, 1, true,
                  {}, {168, 374}, 0.5f),
        setupCase("2992x1344-landscape-r60", {374, 374}, {748, 748}, step60, 1, 1, true,
                  {}, {374, 168}, 0.5f),
        setupCase("2992x2992-dense-r60", {374, 374}, {748, 748}, step60, 0, 0, true),
        setupCase("1081x2401-odd-portrait-r60", {300, 300}, {600, 600}, step60, 0, 0, true,
                  {}, {135, 300}, 0.5f, {}, {270, 600}),
        setupCase("1344x2992-partial-fractional-r60", {374, 374}, {748, 748}, step60, 0, 2, true,
                  {}, {139, 104}, 139.0f / 279.0f, {1, 2}, {279, 209}),
        setupCase("odd-extent-landscape", {192, 180}, {383, 379}, 2.25f, 1, 1, true,
                  {1, 1}, {192, 72}, 192.0f / 383.0f, {}, {383, 145}),
        setupCase("zero-radius-fallback", {128, 128}, {256, 256}, 0.0f, 0, 1, true,
                  {}, {60, 128}),
        setupCase("small-square-fallback", {32, 32}, {64, 64}, step60, 0, 1, true),
        setupCase("one-texel-clamp", {1, 1}, {9, 11}, 0.25f, 1, 1, false),
        setupCase("fractional-scale-offset-clamp", {17, 23}, {43, 35}, 3.125f, 0, 0, false,
                  {1, 1}, {15, 20}, 1.37f, {2, 3}),
        setupCase("odd-edge-helper-horizontal", {3, 12}, {17, 1}, 1.25f, 0, 1, false),
        setupCase("odd-edge-helper-vertical", {12, 3}, {1, 17}, 1.25f, 1, 1, false),
    };
    for (uint32_t axis : {0u, 1u}) {
        for (unsigned pattern = 0; pattern < 4; ++pattern) {
            for (float radius : {0.0f, 0.125f, 2.75f, 8.0f, 42.5f}) {
                const auto name = "case-" + std::to_string(tests.size());
                const auto source = axis ? VkExtent2D{31, 11} : VkExtent2D{11, 31};
                const auto output = axis ? VkExtent2D{61 + (pattern % 2), 55} :
                        VkExtent2D{55, 61 + (pattern % 2)};
                const VkOffset2D origin{int32_t(pattern % 2), int32_t(pattern / 2)};
                tests.push_back(setupCase(name, source, output, radius, axis, pattern, false,
                                          origin, {}, 0.53f));
            }
        }
    }
    return tests;
}
bool Replay::runExact(const Case& test, VkRect2D edit, bool alphaOnly, ExactHistory history,
                      bool injectFault, unsigned samples, std::ostream* csv) {
    Target target(*this);
    const auto compared = comparisonExtent(test);
    const auto stamp = stampRegions(test);
    const auto* stampDraw = history != ExactHistory::Ineligible && area(stamp.seed) ?
            &stamp : nullptr;
    const bool canCompare = history == ExactHistory::Comparable && test.geometry.radius > 0 &&
            (!exactStamp || stampDraw) && compared.width <= test.output.width &&
            compared.height <= test.output.height;
    prepare(target, test);
    if (canCompare) prepareExact(target, test);

    auto after = sourcePixels(test);
    const bool changed = area(edit) != 0;
    for (uint32_t y = 0; y < edit.extent.height; ++y) {
        for (uint32_t x = 0; x < edit.extent.width; ++x) {
            const auto index = (size_t(y + edit.offset.y) * test.source.width + x + edit.offset.x) * 4;
            for (unsigned channel = alphaOnly ? 3 : 0; channel < (alphaOnly ? 4 : 3); ++channel) {
                after[index + channel] ^= 0xff;
            }
        }
    }
    // Replace the pixels without a new texture identity or other source metadata.
    constexpr auto shaderLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    upload(target, test, shaderLayout, &after);
    if (injectFault && canCompare) {
        const VkDescriptorImageInfo stale{nearestSampler, target.exact->priorInput.view, shaderLayout};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = target.exact->compare;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &stale;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }
    const auto draw = [&](unsigned mode, bool timed) {
        if (mode == 2 && canCompare) return render(target, test, exactFinal, timed);
        const bool mayUseStamp = mode == 1 || (mode == 2 && history == ExactHistory::NewGeometry);
        return render(target, test, baseline, timed, mayUseStamp ? stampDraw : nullptr);
    };
    draw(0, false);
    const auto reference = read(target, test);
    draw(1, false);
    const auto sharing = read(target, test);
    draw(2, false);
    const auto candidate = read(target, test);
    const int mismatch = canCompare ?
            255 - int(read(target, test, &target.exact->masks[lastMaskIndex(compared)])[0]) : -1;
    size_t stampDifferences = 0;
    size_t candidateDifferences = 0;
    for (size_t i = 0; i < reference.size(); ++i) {
        stampDifferences += reference[i] != sharing[i];
        candidateDifferences += reference[i] != candidate[i];
    }
    const bool passed = !stampDifferences && !candidateDifferences &&
            (mismatch == -1 || mismatch == (changed ? 255 : 0));
    const char* selection = mismatch == -1 ?
            (stampDraw && history == ExactHistory::NewGeometry ? "stamp-only" : "baseline-fallback") :
            (mismatch ? "recompute" : "reuse");
    std::cout << test.label << " output=" << test.output.width << 'x' << test.output.height
              << " compared_input=" << compared.width << 'x' << compared.height
              << " changed_source_texels=" << area(edit)
              << " compared_rgba8_bytes=" << 2 * reference.size()
              << " stamp_differing_bytes=" << stampDifferences
              << " candidate_differing_bytes=" << candidateDifferences
              << " mask=" << mismatch << " mode=" << selection
              << " result=" << (passed ? "PASS" : "FAIL") << '\n';
    if (!passed || !samples || !test.timing) return passed;

    const char* modes[] = {"baseline", "stamp", "exact"};
    std::array<std::array<unsigned, 3>, 6> orders{{
            {{0, 1, 2}}, {{0, 2, 1}}, {{1, 0, 2}}, {{1, 2, 0}}, {{2, 0, 1}}, {{2, 1, 0}},
    }};
    std::mt19937 rng(exactOrderSeed);
    std::array<std::vector<double>, 3> host, process, timestamps, recording;
    for (int pair = -6; pair < int(samples); ++pair) {
        const auto withinBlock = (pair + 6) % orders.size();
        if (!withinBlock) std::shuffle(orders.begin(), orders.end(), rng);
        unsigned position = 0;
        for (unsigned mode : orders[withinBlock]) {
            const auto sample = draw(mode, true);
            if (pair >= 0) {
                host[mode].push_back(sample.hostMicroseconds);
                process[mode].push_back(sample.processMicroseconds);
                timestamps[mode].push_back(sample.gpuMicroseconds);
                recording[mode].push_back(sample.recordMicroseconds);
                if (csv) {
                    *csv << test.label << ',' << pair << ',' << position << ',' << modes[mode] << ',';
                    if (recordCost) {
                        *csv << sample.recordMicroseconds;
                    } else {
                        *csv << sample.hostMicroseconds << ',' << sample.processMicroseconds << ',';
                        if (timestampBits) *csv << sample.gpuMicroseconds;
                    }
                    *csv << '\n';
                }
            }
            ++position;
        }
    }
    for (unsigned mode = 0; mode < 3; ++mode) {
        std::cout << test.label << " timing=" << modes[mode] << " samples=" << samples;
        if (recordCost) {
            stats("thread_cpu_record_only_us", recording[mode]);
            std::cout << '\n';
            continue;
        }
        stats("host_submit_to_fence_us", host[mode]);
        stats("process_cpu_record_to_fence_us", process[mode]);
        stats(properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? "software_device_timestamp_us" :
              "gpu_timestamp_us", timestamps[mode]);
        std::cout << '\n';
    }
    return passed;
}

unsigned runExactMatrix(Replay& replay, const Options& options, const std::vector<Case>& matrix,
                        std::ostream* csv) {
    unsigned count = 0;
    unsigned failed = 0;
    const auto run = [&](size_t geometry, const char* label, VkRect2D edit = {},
                         bool alphaOnly = false,
                         Replay::ExactHistory history = Replay::ExactHistory::Comparable) {
        auto test = matrix[geometry];
        test.label += "-";
        test.label += label;
        ++count;
        failed += !replay.runExact(test, edit, alphaOnly, history, options.exactNegative,
                                   options.samples, csv);
    };
    if (options.exactSmallOnly) {
        const auto step = matrix[3].geometry.radius;
        const auto small = setupCase("240x512-small-padded", {64, 64}, {128, 128},
                                     step, 0, 1, true, {}, {30, 64});
        const auto smaller = setupCase("180x420-small-padded", {52, 52}, {105, 105},
                                       step, 0, 1, true, {}, {20, 52});
        for (auto test : {small, smaller}) {
            const VkRect2D edit{{0, 0}, test.logicalInput};
            const auto label = test.label;
            test.label = label + "-held";
            failed += !replay.runExact(test, {}, false, Replay::ExactHistory::Comparable,
                                       false, options.samples, csv);
            test.label = label + "-changed";
            failed += !replay.runExact(test, edit, false, Replay::ExactHistory::Comparable,
                                       false, options.samples, csv);
        }
        std::cout << "cases=4 failed=" << failed << '\n';
        return failed;
    }
    run(3, "held-app");
    run(4, "held-wallpaper-crop");
    run(3, "mutating-app", {{0, 0}, {135, 300}});
    run(0, "right-edge-edit", {{167, 87}, {1, 23}});
    run(1, "bottom-edge-edit", {{61, 167}, {29, 1}});
    if (!options.exactNegative) {
        run(5, "odd-trailing-texel", {{191, 71}, {1, 1}});
        run(4, "alpha-only", {{138, 103}, {1, 1}}, true);
        run(2, "dense-no-stamp-unchanged");
        run(2, "dense-no-stamp-changed", {{0, 0}, {374, 374}});
        run(3, "guard-texel", {{135, 299}, {1, 1}}, true);
        run(3, "new-geometry-stamp-only", {}, false, Replay::ExactHistory::NewGeometry);
        run(3, "policy-ineligible-fallback", {}, false, Replay::ExactHistory::Ineligible);
        run(6, "radius-zero-fallback");
        run(8, "one-source-texel");
        run(9, "first-source-texel", {{2, 3}, {1, 1}});
        run(10, "small-target-fallback");
        run(11, "small-target-fallback");
    }
    std::cout << "cases=" << count << " failed=" << failed << '\n';
    return failed;
}

unsigned runDamageMatrix(Replay& replay, const Options& options, const std::vector<Case>& matrix,
                         std::ostream* csv) {
    unsigned count = 0, failed = 0;
    const auto run = [&](Case test, const std::string& tag, VkRect2D sourceEdit, bool partial) {
        ++count;
        test.label += "-" + tag;
        failed += !replay.runDamage(test, sourceEdit, partial, options.samples,
                                    options.damageFault, csv);
    };
    const auto& portrait = matrix[0];
    const auto& landscape = matrix[1];
    if (!options.damageDenseOnly) {
        run(portrait, "right-clamped-edit", {{167, 87}, {1, 23}}, true);
        run(landscape, "bottom-clamped-edit", {{61, 167}, {29, 1}}, true);
    }
    if (options.damageFault.empty()) {
        if (!options.damageDenseOnly) {
            run(portrait, "unchanged", {}, false);
        }
        run(matrix[2], "dense-edit", {{0, 0}, matrix[2].source}, false);
    }
    if (!options.damageDenseOnly && options.damageFault.empty()) {
        run(matrix[3], "interior-edit", {{28, 155}, {13, 19}}, true);
        run(matrix[4], "fractional-offset-clamp-edit", {{138, 41}, {1, 3}}, true);
        run(matrix[5], "odd-offset-edge-edit", {{20, 71}, {15, 1}}, true);
        run(matrix[9], "leading-clamp-edit", {{2, 3}, {1, 4}}, false);
        run(matrix[8], "one-texel-edit", {{0, 0}, {1, 1}}, false);
    }
    std::cout << "cases=" << count << " failed=" << failed << '\n';
    return failed;
}

}

int main(int argc, char** argv) {
    try {
        const auto opts = options(argc, argv);
        std::cout << std::fixed << std::setprecision(3);
        Replay replay;
        replay.initialize(opts);
        std::ofstream csv;
        if (!opts.csv.empty()) {
            csv.open(opts.csv);
            if (!csv) {
                throw std::runtime_error("Cannot open " + opts.csv);
            }
            csv << std::fixed << std::setprecision(4) << "case,pair,order,variant,";
            if (opts.recordCost) {
                csv << "thread_cpu_record_only_us\n";
            } else {
                csv << "host_submit_to_fence_us,process_cpu_record_to_fence_us,device_timestamp_us\n";
            }
        }
        unsigned failed = 0;
        const auto matrix = cases();
        if (opts.exact) {
            failed = runExactMatrix(replay, opts, matrix, csv.is_open() ? &csv : nullptr);
        } else if (opts.damage) {
            failed = runDamageMatrix(replay, opts, matrix, csv.is_open() ? &csv : nullptr);
        } else {
            for (const auto& test : matrix) {
                failed += !replay.run(test, opts.samples, csv.is_open() ? &csv : nullptr);
            }
            std::cout << "cases=" << matrix.size() << " failed=" << failed << '\n';
        }
        if (csv.is_open()) {
            csv.close();
            if (!csv) {
                throw std::runtime_error("Could not finish writing " + opts.csv);
            }
        }
        return failed ? 1 : 0;
    } catch (const std::exception& exception) {
        std::cerr << "error: " << exception.what() << '\n';
        return 2;
    }
}

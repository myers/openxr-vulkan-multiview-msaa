// Vulkan Multiview MSAA — OpenXR test app for Meta Quest
// Benchmark variants controlled by MSAA_MODE define:
//   0 = No MSAA (1x sample count)
//   1 = Explicit 4x MSAA (optimized: transient+lazy+DONT_CARE)
//   2 = MSRTSS 4x (VK_EXT_multisampled_render_to_single_sampled)
// Foveation controlled by USE_FOVEATION define:
//   0 = Off (default)
//   1 = On (VK_EXT_fragment_density_map via XR_FB_foveation)
// SpaceWarp controlled by USE_SPACEWARP define:
//   0 = Off (default)
//   1 = On (XR_FB_space_warp — renders motion vectors, compositor synthesizes frames)

#ifndef MSAA_MODE
#define MSAA_MODE 2  // Default: MSRTSS
#endif

#ifndef USE_FOVEATION
#define USE_FOVEATION 0
#endif

#ifndef USE_SPACEWARP
#define USE_SPACEWARP 0
#endif

#include <android/log.h>
#include <android_native_app_glue.h>

#include <vulkan/vulkan.h>

#define XR_USE_GRAPHICS_API_VULKAN
#define XR_USE_PLATFORM_ANDROID
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <android/asset_manager.h>

#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
#include <sstream>

#define TINYOBJLOADER_IMPLEMENTATION
#include "tinyobjloader/tiny_obj_loader.h"

#define LOG_TAG "VkMultiviewMSAA"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// Embedded SPIR-V shaders
#include "shaders/tri_vert_spv.h"
#include "shaders/tri_frag_spv.h"
#if USE_SPACEWARP
#include "shaders/tri_mv_vert_spv.h"
#include "shaders/tri_mv_frag_spv.h"
#endif

// ============================================================================
// Forward struct declarations (needed before AppState)
// ============================================================================

struct Mat4 {
    float m[16];
};

struct Vertex {
    float pos[3];
    float normal[3];
    float color[3];
};

struct Model {
    uint32_t firstVertex;
    uint32_t vertexCount;
    Mat4 worldMatrix;
};

// ============================================================================
// XR/Vulkan state
// ============================================================================

struct AppState {
    struct android_app* app = nullptr;
    bool resumed = false;
    bool sessionRunning = false;
    bool exitRequested = false;
    bool sceneAnchored = false;
    Mat4 sceneOffset; // transforms scene to be in front of HMD on first frame

    // Scene
    std::vector<Model> models;
    uint32_t totalVertices = 0;
    uint32_t helixStartIndex = 0; // index of first helix sphere in models[]
    static constexpr uint32_t HELIX_COUNT = 30;

    // OpenXR
    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId systemId = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace space = XR_NULL_HANDLE;
    XrSessionState sessionState = XR_SESSION_STATE_UNKNOWN;

    // Vulkan (created via OpenXR)
    VkInstance vkInstance = VK_NULL_HANDLE;
    VkPhysicalDevice vkPhysicalDevice = VK_NULL_HANDLE;
    VkDevice vkDevice = VK_NULL_HANDLE;
    VkQueue vkQueue = VK_NULL_HANDLE;
    uint32_t queueFamilyIndex = 0;

    // Swapchains
    XrSwapchain swapchain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageVulkan2KHR> swapchainImages;
    XrSwapchain depthSwapchain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageVulkan2KHR> depthSwapchainImages;
    std::vector<VkImageView> depthSwapchainImageViews;
    uint32_t swapchainWidth = 0;
    uint32_t swapchainHeight = 0;
    uint32_t eyeCount = 0;

    // Render resources
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    VkBuffer uniformBuffer = VK_NULL_HANDLE;
    VkDeviceMemory uniformMemory = VK_NULL_HANDLE;
    void* uniformMapped = nullptr;
    VkBuffer vertexBuffer = VK_NULL_HANDLE;
    VkDeviceMemory vertexMemory = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSampleCountFlagBits msaaSamples = VK_SAMPLE_COUNT_4_BIT;
    bool useMsrtss = false; // VK_EXT_multisampled_render_to_single_sampled

    // MSAA color + depth images (shared across all swapchain images)
    // msaaColorImage is only used in traditional path (not MSRTSS)
    VkImage msaaColorImage = VK_NULL_HANDLE;
    VkDeviceMemory msaaColorMemory = VK_NULL_HANDLE;
    VkImageView msaaColorView = VK_NULL_HANDLE;
    VkImage depthImage = VK_NULL_HANDLE;
    VkDeviceMemory depthMemory = VK_NULL_HANDLE;
    VkImageView depthView = VK_NULL_HANDLE;

    // Per-swapchain-image
    std::vector<VkImageView> swapchainImageViews;
    std::vector<VkFramebuffer> framebuffers;

    // View info
    std::vector<XrViewConfigurationView> viewConfigs;
    std::vector<XrView> views;
    std::vector<XrCompositionLayerProjectionView> projViews;
    std::vector<XrCompositionLayerDepthInfoKHR> depthInfos;

    // Foveation (fragment density map)
#if USE_FOVEATION
    std::vector<XrSwapchainImageFoveationVulkanFB> foveationImages;
    std::vector<VkImageView> foveationImageViews;
    uint32_t foveationWidth = 0;
    uint32_t foveationHeight = 0;
    // App-created FDM (fallback when runtime doesn't provide VkImages)
    VkImage fdmImage = VK_NULL_HANDLE;
    VkDeviceMemory fdmMemory = VK_NULL_HANDLE;
    VkImageView fdmView = VK_NULL_HANDLE;
    bool hasFdmImages = false;
#endif

    // SpaceWarp (motion vector pass)
#if USE_SPACEWARP
    XrSwapchain mvSwapchain = XR_NULL_HANDLE;
    XrSwapchain mvDepthSwapchain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageVulkan2KHR> mvSwapchainImages;
    std::vector<XrSwapchainImageVulkan2KHR> mvDepthSwapchainImages;
    std::vector<VkImageView> mvImageViews;
    std::vector<VkImageView> mvDepthImageViews;
    std::vector<VkFramebuffer> mvFramebuffers;
    VkRenderPass mvRenderPass = VK_NULL_HANDLE;
    VkPipeline mvPipeline = VK_NULL_HANDLE;
    VkPipelineLayout mvPipelineLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout mvDescriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool mvDescriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet mvDescriptorSet = VK_NULL_HANDLE;
    VkBuffer mvUniformBuffer = VK_NULL_HANDLE;  // previous VP matrices
    VkDeviceMemory mvUniformMemory = VK_NULL_HANDLE;
    void* mvUniformMapped = nullptr;
    uint32_t mvWidth = 0, mvHeight = 0;
    Mat4 prevVpMatrices[2];
    std::vector<Mat4> prevWorldMatrices;
    bool swFirstFrame = true;
#endif

    // Extension function pointers
    PFN_xrCreateVulkanInstanceKHR xrCreateVulkanInstanceKHR = nullptr;
    PFN_xrCreateVulkanDeviceKHR xrCreateVulkanDeviceKHR = nullptr;
    PFN_xrGetVulkanGraphicsDevice2KHR xrGetVulkanGraphicsDevice2KHR = nullptr;
    PFN_xrGetVulkanGraphicsRequirements2KHR xrGetVulkanGraphicsRequirements2KHR = nullptr;
};

// ============================================================================
// Math helpers (minimal, no GLM)
// ============================================================================

static Mat4 mat4Identity() {
    Mat4 r = {};
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
    return r;
}

static Mat4 mat4Multiply(const Mat4& a, const Mat4& b) {
    Mat4 r = {};
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            for (int k = 0; k < 4; k++)
                r.m[j * 4 + i] += a.m[k * 4 + i] * b.m[j * 4 + k];
    return r;
}

static Mat4 mat4FromQuat(const XrQuaternionf& q) {
    Mat4 r = mat4Identity();
    float x2 = q.x + q.x, y2 = q.y + q.y, z2 = q.z + q.z;
    float xx = q.x * x2, xy = q.x * y2, xz = q.x * z2;
    float yy = q.y * y2, yz = q.y * z2, zz = q.z * z2;
    float wx = q.w * x2, wy = q.w * y2, wz = q.w * z2;
    r.m[0] = 1 - (yy + zz); r.m[1] = xy + wz;       r.m[2] = xz - wy;
    r.m[4] = xy - wz;       r.m[5] = 1 - (xx + zz);  r.m[6] = yz + wx;
    r.m[8] = xz + wy;       r.m[9] = yz - wx;        r.m[10] = 1 - (xx + yy);
    return r;
}

static Mat4 mat4Translate(float x, float y, float z) {
    Mat4 r = mat4Identity();
    r.m[12] = x; r.m[13] = y; r.m[14] = z;
    return r;
}

static Mat4 mat4InvertRigid(const Mat4& m) {
    // For rigid body transforms: inverse = transpose rotation + negate translation
    Mat4 r = {};
    r.m[0] = m.m[0]; r.m[1] = m.m[4]; r.m[2] = m.m[8];
    r.m[4] = m.m[1]; r.m[5] = m.m[5]; r.m[6] = m.m[9];
    r.m[8] = m.m[2]; r.m[9] = m.m[6]; r.m[10] = m.m[10];
    r.m[12] = -(r.m[0]*m.m[12] + r.m[4]*m.m[13] + r.m[8]*m.m[14]);
    r.m[13] = -(r.m[1]*m.m[12] + r.m[5]*m.m[13] + r.m[9]*m.m[14]);
    r.m[14] = -(r.m[2]*m.m[12] + r.m[6]*m.m[13] + r.m[10]*m.m[14]);
    r.m[15] = 1.0f;
    return r;
}

static Mat4 mat4Projection(const XrFovf& fov, float nearZ, float farZ) {
    float l = tanf(fov.angleLeft);
    float r = tanf(fov.angleRight);
    float u = tanf(fov.angleUp);
    float d = tanf(fov.angleDown);
    float w = r - l;
    float h = d - u;
    Mat4 p = {};
    p.m[0] = 2.0f / w;
    p.m[5] = 2.0f / h;
    p.m[8] = (r + l) / w;
    p.m[9] = (u + d) / h;
    p.m[10] = -(farZ + nearZ) / (farZ - nearZ);
    p.m[11] = -1.0f;
    p.m[14] = -(farZ * (nearZ + nearZ)) / (farZ - nearZ);
    return p;
}

static Mat4 mat4RotateY(float radians) {
    Mat4 r = mat4Identity();
    float c = cosf(radians), sn = sinf(radians);
    r.m[0] = c;  r.m[2] = sn;
    r.m[8] = -sn; r.m[10] = c;
    return r;
}

static Mat4 mat4View(const XrPosef& pose) {
    Mat4 rot = mat4FromQuat(pose.orientation);
    Mat4 trans = mat4Translate(pose.position.x, pose.position.y, pose.position.z);
    Mat4 world = mat4Multiply(trans, rot);
    return mat4InvertRigid(world);
}

// ============================================================================
// Vulkan helpers
// ============================================================================

static uint32_t findMemoryType(VkPhysicalDevice pd, uint32_t typeFilter, VkMemoryPropertyFlags props) {
    VkPhysicalDeviceMemoryProperties memProps;
    vkGetPhysicalDeviceMemoryProperties(pd, &memProps);
    for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
        if ((typeFilter & (1 << i)) && (memProps.memoryTypes[i].propertyFlags & props) == props)
            return i;
    }
    LOGE("Failed to find suitable memory type");
    return 0;
}

static void createImage(AppState& s, uint32_t w, uint32_t h, uint32_t layers,
                         VkFormat format, VkSampleCountFlagBits samples,
                         VkImageUsageFlags usage, VkImageAspectFlags aspect,
                         VkImage& image, VkDeviceMemory& memory, VkImageView& view,
                         VkImageCreateFlags createFlags = 0, bool transient = false) {
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = createFlags;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {w, h, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = layers;
    ci.samples = samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    if (transient) {
        ci.usage |= VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    }
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    vkCreateImage(s.vkDevice, &ci, nullptr, &image);

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(s.vkDevice, image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;

    // Try lazy allocation for transient images (zero physical memory on tile-based GPUs)
    VkMemoryPropertyFlags memProps = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    if (transient) {
        memProps = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    }
    // Check if desired memory type exists, fall back to just DEVICE_LOCAL
    VkPhysicalDeviceMemoryProperties memProperties;
    vkGetPhysicalDeviceMemoryProperties(s.vkPhysicalDevice, &memProperties);
    bool found = false;
    for (uint32_t i = 0; i < memProperties.memoryTypeCount; i++) {
        if ((req.memoryTypeBits & (1 << i)) && (memProperties.memoryTypes[i].propertyFlags & memProps) == memProps) {
            ai.memoryTypeIndex = i;
            found = true;
            break;
        }
    }
    if (!found) {
        if (transient) {
            LOGI("LAZILY_ALLOCATED not available, falling back to DEVICE_LOCAL");
        }
        ai.memoryTypeIndex = findMemoryType(s.vkPhysicalDevice, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    } else if (transient) {
        LOGI("Using LAZILY_ALLOCATED memory for transient image (%ux%u, %u layers, %dx)", w, h, layers, samples);
    }

    vkAllocateMemory(s.vkDevice, &ai, nullptr, &memory);
    vkBindImageMemory(s.vkDevice, image, memory, 0);

    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image;
    vi.viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange = {aspect, 0, 1, 0, layers};
    vkCreateImageView(s.vkDevice, &vi, nullptr, &view);
}

static VkShaderModule createShaderModule(VkDevice device, const unsigned char* code, unsigned int size) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = size;
    ci.pCode = reinterpret_cast<const uint32_t*>(code);
    VkShaderModule m;
    vkCreateShaderModule(device, &ci, nullptr, &m);
    return m;
}

// ============================================================================
// Asset loading
// ============================================================================

static std::string loadAssetString(AAssetManager* mgr, const char* path) {
    AAsset* asset = AAssetManager_open(mgr, path, AASSET_MODE_BUFFER);
    if (!asset) { LOGE("Failed to open asset: %s", path); return ""; }
    size_t len = AAsset_getLength(asset);
    std::string data(len, '\0');
    AAsset_read(asset, &data[0], len);
    AAsset_close(asset);
    return data;
}

static bool loadObjModel(AAssetManager* mgr, const char* path,
                          std::vector<Vertex>& vertices, std::vector<Model>& models,
                          float r, float g, float b, bool colorFromNormals = false) {
    std::string objData = loadAssetString(mgr, path);
    if (objData.empty()) return false;

    tinyobj::attrib_t attrib;
    std::vector<tinyobj::shape_t> shapes;
    std::string err;
    std::istringstream stream(objData);
    if (!tinyobj::LoadObj(&attrib, &shapes, nullptr, nullptr, &err, &stream)) {
        LOGE("Failed to load OBJ %s: %s", path, err.c_str());
        return false;
    }

    uint32_t firstVertex = static_cast<uint32_t>(vertices.size());
    for (const auto& shape : shapes) {
        for (const auto& idx : shape.mesh.indices) {
            Vertex v{};
            v.pos[0] = attrib.vertices[3 * idx.vertex_index + 0];
            v.pos[1] = attrib.vertices[3 * idx.vertex_index + 1];
            v.pos[2] = attrib.vertices[3 * idx.vertex_index + 2];
            if (idx.normal_index >= 0) {
                v.normal[0] = attrib.normals[3 * idx.normal_index + 0];
                v.normal[1] = attrib.normals[3 * idx.normal_index + 1];
                v.normal[2] = attrib.normals[3 * idx.normal_index + 2];
            }
            if (colorFromNormals) {
                v.color[0] = v.normal[0];
                v.color[1] = v.normal[1];
                v.color[2] = v.normal[2];
            } else {
                v.color[0] = r; v.color[1] = g; v.color[2] = b;
            }
            vertices.push_back(v);
        }
    }
    uint32_t vertCount = static_cast<uint32_t>(vertices.size()) - firstVertex;

    // All models sharing this OBJ get the same vertex range
    // (caller sets world matrices individually)
    Model m{};
    m.firstVertex = firstVertex;
    m.vertexCount = vertCount;
    m.worldMatrix = mat4Identity();
    models.push_back(m);

    LOGI("Loaded %s: %u vertices", path, vertCount);
    return true;
}

// ============================================================================
// Procedural icosphere generation
// ============================================================================

static void generateIcosphere(std::vector<Vertex>& vertices, float radius,
                               float r, float g, float b) {
    // Golden ratio
    const float t = (1.0f + sqrtf(5.0f)) / 2.0f;

    // 12 icosahedron vertices (normalized to unit sphere)
    struct Vec3 { float x, y, z; };
    auto normalize = [](Vec3 v) -> Vec3 {
        float len = sqrtf(v.x*v.x + v.y*v.y + v.z*v.z);
        return {v.x/len, v.y/len, v.z/len};
    };
    Vec3 ico[12] = {
        normalize({-1,  t,  0}), normalize({ 1,  t,  0}),
        normalize({-1, -t,  0}), normalize({ 1, -t,  0}),
        normalize({ 0, -1,  t}), normalize({ 0,  1,  t}),
        normalize({ 0, -1, -t}), normalize({ 0,  1, -t}),
        normalize({ t,  0, -1}), normalize({ t,  0,  1}),
        normalize({-t,  0, -1}), normalize({-t,  0,  1}),
    };

    // 20 icosahedron faces
    int faces[][3] = {
        {0,11,5}, {0,5,1}, {0,1,7}, {0,7,10}, {0,10,11},
        {1,5,9}, {5,11,4}, {11,10,2}, {10,7,6}, {7,1,8},
        {3,9,4}, {3,4,2}, {3,2,6}, {3,6,8}, {3,8,9},
        {4,9,5}, {2,4,11}, {6,2,10}, {8,6,7}, {9,8,1},
    };

    // Subdivide once: split each face into 4
    struct Triangle { Vec3 a, b, c; };
    std::vector<Triangle> tris;
    for (auto& f : faces) {
        tris.push_back({ico[f[0]], ico[f[1]], ico[f[2]]});
    }
    std::vector<Triangle> subdiv;
    for (auto& tri : tris) {
        Vec3 m01 = normalize({(tri.a.x+tri.b.x)/2, (tri.a.y+tri.b.y)/2, (tri.a.z+tri.b.z)/2});
        Vec3 m12 = normalize({(tri.b.x+tri.c.x)/2, (tri.b.y+tri.c.y)/2, (tri.b.z+tri.c.z)/2});
        Vec3 m20 = normalize({(tri.c.x+tri.a.x)/2, (tri.c.y+tri.a.y)/2, (tri.c.z+tri.a.z)/2});
        subdiv.push_back({tri.a, m01, m20});
        subdiv.push_back({tri.b, m12, m01});
        subdiv.push_back({tri.c, m20, m12});
        subdiv.push_back({m01, m12, m20});
    }

    // Emit vertices (80 triangles = 240 vertices)
    for (auto& tri : subdiv) {
        Vec3 pts[3] = {tri.a, tri.b, tri.c};
        // Face normal
        Vec3 e1 = {pts[1].x-pts[0].x, pts[1].y-pts[0].y, pts[1].z-pts[0].z};
        Vec3 e2 = {pts[2].x-pts[0].x, pts[2].y-pts[0].y, pts[2].z-pts[0].z};
        Vec3 fn = normalize({e1.y*e2.z - e1.z*e2.y, e1.z*e2.x - e1.x*e2.z, e1.x*e2.y - e1.y*e2.x});
        for (auto& p : pts) {
            Vertex v{};
            v.pos[0] = p.x * radius;
            v.pos[1] = p.y * radius;
            v.pos[2] = p.z * radius;
            // Use vertex normal (smooth shading on sphere)
            v.normal[0] = p.x; v.normal[1] = p.y; v.normal[2] = p.z;
            v.color[0] = r; v.color[1] = g; v.color[2] = b;
            vertices.push_back(v);
        }
    }
}

// HSV to RGB (h in [0,1], s=1, v=1)
static void hsvToRgb(float h, float& r, float& g, float& b) {
    int i = static_cast<int>(h * 6.0f);
    float f = h * 6.0f - i;
    switch (i % 6) {
        case 0: r=1; g=f; b=0; break;
        case 1: r=1-f; g=1; b=0; break;
        case 2: r=0; g=1; b=f; break;
        case 3: r=0; g=1-f; b=1; break;
        case 4: r=f; g=0; b=1; break;
        case 5: r=1; g=0; b=1-f; break;
    }
}

// ============================================================================
// OpenXR initialization
// ============================================================================

static bool initOpenXR(AppState& s) {
    LOGI("Initializing OpenXR...");

    // Initialize loader on Android
    PFN_xrInitializeLoaderKHR xrInitializeLoaderKHR = nullptr;
    xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
                          reinterpret_cast<PFN_xrVoidFunction*>(&xrInitializeLoaderKHR));
    if (xrInitializeLoaderKHR) {
        XrLoaderInitInfoAndroidKHR loaderInfo{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
        loaderInfo.applicationVM = s.app->activity->vm;
        loaderInfo.applicationContext = s.app->activity->clazz;
        xrInitializeLoaderKHR(reinterpret_cast<XrLoaderInitInfoBaseHeaderKHR*>(&loaderInfo));
    }

    // Enumerate OpenXR extensions
    {
        uint32_t extCount = 0;
        xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr);
        std::vector<XrExtensionProperties> xrExts(extCount);
        for (auto& e : xrExts) { e.type = XR_TYPE_EXTENSION_PROPERTIES; e.next = nullptr; }
        xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, xrExts.data());
        LOGI("=== OpenXR extensions (%u) ===", extCount);
        bool hasSpaceWarp = false;
        bool hasFrameSynthesis = false;
        for (const auto& e : xrExts) {
            LOGI("  XR: %s (v%u)", e.extensionName, e.extensionVersion);
            if (strcmp(e.extensionName, "XR_FB_space_warp") == 0) hasSpaceWarp = true;
            if (strcmp(e.extensionName, "XR_EXT_frame_synthesis") == 0) hasFrameSynthesis = true;
        }
        LOGI("=== SpaceWarp probe: XR_FB_space_warp=%s, XR_EXT_frame_synthesis=%s ===",
             hasSpaceWarp ? "YES" : "NO", hasFrameSynthesis ? "YES" : "NO");
    }

    // Create XR instance
    std::vector<const char*> xrExtensions = {
        XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME,
        XR_KHR_COMPOSITION_LAYER_DEPTH_EXTENSION_NAME,
        XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME,
#if USE_FOVEATION
        XR_FB_FOVEATION_EXTENSION_NAME,
        XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME,
        XR_FB_FOVEATION_VULKAN_EXTENSION_NAME,
        XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME,
        XR_FB_SWAPCHAIN_UPDATE_STATE_VULKAN_EXTENSION_NAME,
#endif
        // Always enable space warp extension (probe showed it's available on Quest 2+3)
        XR_FB_SPACE_WARP_EXTENSION_NAME,
    };
#if MSAA_MODE == 2
    // Request META vulkan swapchain extension for MSRTSS swapchain image flags
    {
        uint32_t extCount = 0;
        xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr);
        std::vector<XrExtensionProperties> xrExts(extCount);
        for (auto& e : xrExts) { e.type = XR_TYPE_EXTENSION_PROPERTIES; e.next = nullptr; }
        xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, xrExts.data());
        for (const auto& e : xrExts) {
            if (strcmp(e.extensionName, "XR_META_vulkan_swapchain_create_info") == 0) {
                xrExtensions.push_back("XR_META_vulkan_swapchain_create_info");
                LOGI("XR_META_vulkan_swapchain_create_info: AVAILABLE, enabling");
            }
        }
    }
#endif

    XrInstanceCreateInfoAndroidKHR androidInfo{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    androidInfo.applicationVM = s.app->activity->vm;
    androidInfo.applicationActivity = s.app->activity->clazz;

    XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
    ici.next = &androidInfo;
    ici.enabledExtensionCount = static_cast<uint32_t>(xrExtensions.size());
    ici.enabledExtensionNames = xrExtensions.data();
    strcpy(ici.applicationInfo.applicationName, "VkMultiviewMSAA");
    ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);

    if (xrCreateInstance(&ici, &s.instance) != XR_SUCCESS) {
        LOGE("Failed to create XR instance");
        return false;
    }
    LOGI("XR instance created");

    // Load extension functions
    xrGetInstanceProcAddr(s.instance, "xrCreateVulkanInstanceKHR",
                          reinterpret_cast<PFN_xrVoidFunction*>(&s.xrCreateVulkanInstanceKHR));
    xrGetInstanceProcAddr(s.instance, "xrCreateVulkanDeviceKHR",
                          reinterpret_cast<PFN_xrVoidFunction*>(&s.xrCreateVulkanDeviceKHR));
    xrGetInstanceProcAddr(s.instance, "xrGetVulkanGraphicsDevice2KHR",
                          reinterpret_cast<PFN_xrVoidFunction*>(&s.xrGetVulkanGraphicsDevice2KHR));
    xrGetInstanceProcAddr(s.instance, "xrGetVulkanGraphicsRequirements2KHR",
                          reinterpret_cast<PFN_xrVoidFunction*>(&s.xrGetVulkanGraphicsRequirements2KHR));

    // Get system
    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (xrGetSystem(s.instance, &sgi, &s.systemId) != XR_SUCCESS) {
        LOGE("Failed to get XR system");
        return false;
    }
    LOGI("XR system acquired");

    // Query SpaceWarp system properties (recommended MV resolution)
    {
        XrSystemSpaceWarpPropertiesFB spaceWarpProps{XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB};
        XrSystemProperties sysProps{XR_TYPE_SYSTEM_PROPERTIES};
        sysProps.next = &spaceWarpProps;
        XrResult spResult = xrGetSystemProperties(s.instance, s.systemId, &sysProps);
        if (spResult == XR_SUCCESS) {
            LOGI("=== SpaceWarp system properties ===");
            LOGI("  Recommended MV resolution: %ux%u",
                 spaceWarpProps.recommendedMotionVectorImageRectWidth,
                 spaceWarpProps.recommendedMotionVectorImageRectHeight);
#if USE_SPACEWARP
            s.mvWidth = spaceWarpProps.recommendedMotionVectorImageRectWidth;
            s.mvHeight = spaceWarpProps.recommendedMotionVectorImageRectHeight;
#endif
        } else {
            LOGI("SpaceWarp system properties query failed (XrResult=%d) — extension may not be enabled", spResult);
        }
    }

    // Get view configuration
    uint32_t viewCount = 0;
    xrEnumerateViewConfigurationViews(s.instance, s.systemId,
        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &viewCount, nullptr);
    s.viewConfigs.resize(viewCount);
    for (auto& vc : s.viewConfigs) { vc.type = XR_TYPE_VIEW_CONFIGURATION_VIEW; vc.next = nullptr; }
    xrEnumerateViewConfigurationViews(s.instance, s.systemId,
        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, viewCount, &viewCount, s.viewConfigs.data());
    s.eyeCount = viewCount;
    LOGI("Eye count: %u, resolution: %ux%u", viewCount,
         s.viewConfigs[0].recommendedImageRectWidth, s.viewConfigs[0].recommendedImageRectHeight);

#if USE_SPACEWARP
    // Fallback MV resolution if system properties didn't provide one
    if (s.mvWidth == 0 || s.mvHeight == 0) {
        s.mvWidth = s.viewConfigs[0].recommendedImageRectWidth / 2;
        s.mvHeight = s.viewConfigs[0].recommendedImageRectHeight / 2;
        LOGI("SpaceWarp: using fallback MV resolution: %ux%u", s.mvWidth, s.mvHeight);
    }
    LOGI("*** SpaceWarp: MV resolution %ux%u ***", s.mvWidth, s.mvHeight);
#endif

    // Create Vulkan instance via OpenXR
    VkApplicationInfo vai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    vai.apiVersion = VK_API_VERSION_1_1;
    vai.pApplicationName = "VkMultiviewMSAA";

    VkInstanceCreateInfo vici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    vici.pApplicationInfo = &vai;

    XrVulkanInstanceCreateInfoKHR xrvici{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    xrvici.systemId = s.systemId;
    xrvici.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
    xrvici.vulkanCreateInfo = &vici;
    VkResult vkResult;
    if (s.xrCreateVulkanInstanceKHR(s.instance, &xrvici, &s.vkInstance, &vkResult) != XR_SUCCESS) {
        LOGE("Failed to create Vulkan instance via XR");
        return false;
    }
    LOGI("Vulkan instance created");

    // Get physical device
    XrVulkanGraphicsDeviceGetInfoKHR gdgi{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
    gdgi.systemId = s.systemId;
    gdgi.vulkanInstance = s.vkInstance;
    s.xrGetVulkanGraphicsDevice2KHR(s.instance, &gdgi, &s.vkPhysicalDevice);

    // Find graphics queue family
    uint32_t qfCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(s.vkPhysicalDevice, &qfCount, nullptr);
    std::vector<VkQueueFamilyProperties> qfProps(qfCount);
    vkGetPhysicalDeviceQueueFamilyProperties(s.vkPhysicalDevice, &qfCount, qfProps.data());
    for (uint32_t i = 0; i < qfCount; i++) {
        if (qfProps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            s.queueFamilyIndex = i;
            break;
        }
    }

    // Check MSAA support
    VkPhysicalDeviceProperties pdProps;
    vkGetPhysicalDeviceProperties(s.vkPhysicalDevice, &pdProps);
    LOGI("GPU: %s", pdProps.deviceName);
    VkSampleCountFlags sampleFlags = pdProps.limits.framebufferColorSampleCounts &
                                     pdProps.limits.framebufferDepthSampleCounts;
    if (sampleFlags & VK_SAMPLE_COUNT_4_BIT) s.msaaSamples = VK_SAMPLE_COUNT_4_BIT;
    else if (sampleFlags & VK_SAMPLE_COUNT_2_BIT) s.msaaSamples = VK_SAMPLE_COUNT_2_BIT;
    else s.msaaSamples = VK_SAMPLE_COUNT_1_BIT;
    LOGI("MSAA samples: %d", s.msaaSamples);

    // Enumerate Vulkan device extensions + check MSRTSS support
    bool msrtssExtAvailable = false;

    // Check multiview support (always needed)
    VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceMultiviewFeatures mvFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
    features2.pNext = &mvFeatures;

#if MSAA_MODE == 2
    // Only probe for MSRTSS when we intend to use it
    {
        uint32_t extCount = 0;
        vkEnumerateDeviceExtensionProperties(s.vkPhysicalDevice, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> vkExts(extCount);
        vkEnumerateDeviceExtensionProperties(s.vkPhysicalDevice, nullptr, &extCount, vkExts.data());
        LOGI("=== Vulkan device extensions (%u) ===", extCount);
        for (const auto& e : vkExts) {
            if (strstr(e.extensionName, "multisample") || strstr(e.extensionName, "multiview") ||
                strstr(e.extensionName, "MSRT") || strstr(e.extensionName, "render_to_single")) {
                LOGI("  VK: %s (v%u) ***", e.extensionName, e.specVersion);
            }
            if (strcmp(e.extensionName, VK_EXT_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_EXTENSION_NAME) == 0) {
                msrtssExtAvailable = true;
            }
        }
        LOGI("VK_EXT_multisampled_render_to_single_sampled: %s", msrtssExtAvailable ? "AVAILABLE" : "NOT FOUND");
    }

    VkPhysicalDeviceMultisampledRenderToSingleSampledFeaturesEXT msrtssFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_FEATURES_EXT};
    if (msrtssExtAvailable) {
        msrtssFeatures.pNext = nullptr;
        mvFeatures.pNext = &msrtssFeatures;
    }
#endif

    vkGetPhysicalDeviceFeatures2(s.vkPhysicalDevice, &features2);
    LOGI("Multiview supported: %s", mvFeatures.multiview ? "YES" : "NO");

#if MSAA_MODE == 2
    if (msrtssExtAvailable) {
        LOGI("MSRTSS feature supported: %s", msrtssFeatures.multisampledRenderToSingleSampled ? "YES" : "NO");
        if (msrtssFeatures.multisampledRenderToSingleSampled) {
            s.useMsrtss = true;
        }
    }
#endif
    // Override based on compile-time MSAA_MODE
#if MSAA_MODE == 0
    s.useMsrtss = false;
    s.msaaSamples = VK_SAMPLE_COUNT_1_BIT;
    LOGI("*** MSAA_MODE=0: No MSAA ***");
#elif MSAA_MODE == 1
    s.useMsrtss = false;
    LOGI("*** MSAA_MODE=1: Explicit %dx MSAA (optimized: transient+lazy) ***", s.msaaSamples);
#elif MSAA_MODE == 2
    LOGI("*** MSAA_MODE=2: MSRTSS %dx ***", s.msaaSamples);
    // useMsrtss already set from feature detection above
    if (!s.useMsrtss) {
        LOGE("MSRTSS requested but not available! Falling back to explicit MSAA.");
    }
#endif

    // Build Vulkan device extension list
    std::vector<const char*> vkDeviceExtensions;
#if MSAA_MODE == 2
    if (s.useMsrtss) {
        vkDeviceExtensions.push_back(VK_EXT_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_EXTENSION_NAME);
    }
#endif
#if USE_FOVEATION
    vkDeviceExtensions.push_back(VK_EXT_FRAGMENT_DENSITY_MAP_EXTENSION_NAME);
    LOGI("Foveation: enabling VK_EXT_fragment_density_map");
#endif

    // Create Vulkan device via OpenXR
    float queuePriority = 1.0f;
    VkDeviceQueueCreateInfo dqci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    dqci.queueFamilyIndex = s.queueFamilyIndex;
    dqci.queueCount = 1;
    dqci.pQueuePriorities = &queuePriority;

    mvFeatures.multiview = VK_TRUE;
#if MSAA_MODE == 2
    if (s.useMsrtss) {
        msrtssFeatures.multisampledRenderToSingleSampled = VK_TRUE;
        mvFeatures.pNext = &msrtssFeatures;
    } else {
        mvFeatures.pNext = nullptr;
    }
#else
    mvFeatures.pNext = nullptr;
#endif

    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &mvFeatures;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &dqci;
    dci.enabledExtensionCount = static_cast<uint32_t>(vkDeviceExtensions.size());
    dci.ppEnabledExtensionNames = vkDeviceExtensions.data();

    XrVulkanDeviceCreateInfoKHR xrdci{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    xrdci.systemId = s.systemId;
    xrdci.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
    xrdci.vulkanCreateInfo = &dci;
    xrdci.vulkanPhysicalDevice = s.vkPhysicalDevice;
    if (s.xrCreateVulkanDeviceKHR(s.instance, &xrdci, &s.vkDevice, &vkResult) != XR_SUCCESS) {
        LOGE("Failed to create Vulkan device via XR");
        return false;
    }
    vkGetDeviceQueue(s.vkDevice, s.queueFamilyIndex, 0, &s.vkQueue);
    LOGI("Vulkan device created (MSRTSS %s)", s.useMsrtss ? "enabled" : "disabled");

    // Graphics requirements (must be called before session creation)
    XrGraphicsRequirementsVulkan2KHR graphicsReqs{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    s.xrGetVulkanGraphicsRequirements2KHR(s.instance, s.systemId, &graphicsReqs);

    // Create session
    XrGraphicsBindingVulkan2KHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
    binding.instance = s.vkInstance;
    binding.physicalDevice = s.vkPhysicalDevice;
    binding.device = s.vkDevice;
    binding.queueFamilyIndex = s.queueFamilyIndex;
    binding.queueIndex = 0;

    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &binding;
    sci.systemId = s.systemId;
    if (xrCreateSession(s.instance, &sci, &s.session) != XR_SUCCESS) {
        LOGE("Failed to create XR session");
        return false;
    }
    LOGI("XR session created");

    // Create reference space
    XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    rsci.poseInReferenceSpace = {{0, 0, 0, 1}, {0, 0, 0}};
    xrCreateReferenceSpace(s.session, &rsci, &s.space);

    // Use native Quest 3 resolution (2064x2208) instead of recommended (1680x1760)
    // This is 52% more pixels — stresses fill rate for foveation benchmarks
    s.swapchainWidth = 2064;
    s.swapchainHeight = 2208;
    LOGI("Using NATIVE resolution: %ux%u (recommended was: %ux%u)",
         s.swapchainWidth, s.swapchainHeight,
         s.viewConfigs[0].recommendedImageRectWidth,
         s.viewConfigs[0].recommendedImageRectHeight);

    XrSwapchainCreateInfo swci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    swci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    swci.format = VK_FORMAT_R8G8B8A8_SRGB;
    swci.sampleCount = 1;
    swci.width = s.swapchainWidth;
    swci.height = s.swapchainHeight;
    swci.faceCount = 1;
    swci.arraySize = s.eyeCount;
    swci.mipCount = 1;

    // Chain extensions into swapchain create info
#if USE_FOVEATION
    // Request fragment density map images from runtime
    XrSwapchainCreateInfoFoveationFB foveationCreateInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB};
    // Try both flags — SCALED_BIN is the GLES approach, FRAGMENT_DENSITY_MAP is Vulkan
    foveationCreateInfo.flags = XR_SWAPCHAIN_CREATE_FOVEATION_SCALED_BIN_BIT_FB |
                                XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB;
    swci.next = &foveationCreateInfo;
    LOGI("Chaining XrSwapchainCreateInfoFoveationFB with FRAGMENT_DENSITY_MAP flag");
#endif

    // If using MSRTSS, chain XR_META_vulkan_swapchain_create_info to add MSRTSS image flag
    XrVulkanSwapchainCreateInfoMETA metaSwapchainInfo{XR_TYPE_VULKAN_SWAPCHAIN_CREATE_INFO_META};
    metaSwapchainInfo.additionalCreateFlags = 0;
    metaSwapchainInfo.additionalUsageFlags = 0;
    if (s.useMsrtss) {
        metaSwapchainInfo.additionalCreateFlags = VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT;
        // Chain: swci -> metaSwapchainInfo -> foveationCreateInfo (if USE_FOVEATION)
        metaSwapchainInfo.next = const_cast<void*>(swci.next);
        swci.next = &metaSwapchainInfo;
        LOGI("Chaining XR_META_vulkan_swapchain_create_info with MSRTSS flag");
    }

    XrResult swResult = xrCreateSwapchain(s.session, &swci, &s.swapchain);
    if (swResult != XR_SUCCESS) {
        LOGE("Failed to create swapchain (XrResult=%d)", swResult);
        if (s.useMsrtss) {
            LOGE("Retrying without MSRTSS swapchain flag...");
            swci.next = nullptr;
            s.useMsrtss = false;
            swResult = xrCreateSwapchain(s.session, &swci, &s.swapchain);
            if (swResult != XR_SUCCESS) {
                LOGE("Swapchain creation failed even without MSRTSS");
                return false;
            }
        } else {
            return false;
        }
    }

    // Enumerate swapchain images
    uint32_t imageCount = 0;
    xrEnumerateSwapchainImages(s.swapchain, 0, &imageCount, nullptr);
    s.swapchainImages.resize(imageCount);
#if USE_FOVEATION
    // Chain foveation structs to get fragment density map images
    s.foveationImages.resize(imageCount);
    for (uint32_t i = 0; i < imageCount; i++) {
        s.foveationImages[i].type = XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB;
        s.foveationImages[i].next = nullptr;
        s.swapchainImages[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR;
        s.swapchainImages[i].next = &s.foveationImages[i];
    }
#else
    for (auto& img : s.swapchainImages) { img.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR; img.next = nullptr; }
#endif
    xrEnumerateSwapchainImages(s.swapchain, imageCount, &imageCount,
                               reinterpret_cast<XrSwapchainImageBaseHeader*>(s.swapchainImages.data()));
    LOGI("Color swapchain created: %ux%u, %u images, %u layers", s.swapchainWidth, s.swapchainHeight, imageCount, s.eyeCount);

#if USE_FOVEATION
    // Apply foveation profile AFTER swapchain creation + enumeration (Godot's order)
    {
        PFN_xrCreateFoveationProfileFB xrCreateFoveationProfileFB = nullptr;
        PFN_xrUpdateSwapchainFB xrUpdateSwapchainFB = nullptr;
        xrGetInstanceProcAddr(s.instance, "xrCreateFoveationProfileFB",
                              reinterpret_cast<PFN_xrVoidFunction*>(&xrCreateFoveationProfileFB));
        xrGetInstanceProcAddr(s.instance, "xrUpdateSwapchainFB",
                              reinterpret_cast<PFN_xrVoidFunction*>(&xrUpdateSwapchainFB));

        if (xrCreateFoveationProfileFB && xrUpdateSwapchainFB) {
            XrFoveationLevelProfileCreateInfoFB levelInfo{XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB};
            levelInfo.level = XR_FOVEATION_LEVEL_HIGH_FB;
            levelInfo.verticalOffset = 0.0f;
            levelInfo.dynamic = XR_FOVEATION_DYNAMIC_DISABLED_FB;

            XrFoveationProfileCreateInfoFB profileInfo{XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB};
            profileInfo.next = &levelInfo;

            XrFoveationProfileFB profile = XR_NULL_HANDLE;
            if (xrCreateFoveationProfileFB(s.session, &profileInfo, &profile) == XR_SUCCESS) {
                XrSwapchainStateFoveationFB foveationState{XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB};
                foveationState.profile = profile;
                XrResult updateResult = xrUpdateSwapchainFB(s.swapchain,
                    reinterpret_cast<XrSwapchainStateBaseHeaderFB*>(&foveationState));
                LOGI("Foveation profile (HIGH) applied to swapchain: %s",
                     updateResult == XR_SUCCESS ? "OK" : "FAILED");

                PFN_xrDestroyFoveationProfileFB xrDestroyFoveationProfileFB = nullptr;
                xrGetInstanceProcAddr(s.instance, "xrDestroyFoveationProfileFB",
                                      reinterpret_cast<PFN_xrVoidFunction*>(&xrDestroyFoveationProfileFB));
                if (xrDestroyFoveationProfileFB) xrDestroyFoveationProfileFB(profile);
            }
        }
    }

    // Re-enumerate after profile applied to get FDM images
    LOGI("Re-enumerating swapchain images after foveation profile...");
    for (uint32_t i = 0; i < imageCount; i++) {
        s.foveationImages[i].type = XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB;
        s.foveationImages[i].next = nullptr;
        s.foveationImages[i].image = VK_NULL_HANDLE;
        s.foveationImages[i].width = 0;
        s.foveationImages[i].height = 0;
        s.swapchainImages[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR;
        s.swapchainImages[i].next = &s.foveationImages[i];
    }
    xrEnumerateSwapchainImages(s.swapchain, imageCount, &imageCount,
                               reinterpret_cast<XrSwapchainImageBaseHeader*>(s.swapchainImages.data()));

    // Log foveation density map info
    for (uint32_t i = 0; i < imageCount; i++) {
        LOGI("Foveation image %u: %ux%u, VkImage=%p", i,
             s.foveationImages[i].width, s.foveationImages[i].height,
             (void*)s.foveationImages[i].image);
    }
    if (imageCount > 0) {
        s.foveationWidth = s.foveationImages[0].width;
        s.foveationHeight = s.foveationImages[0].height;
    }
#endif

    // Create depth swapchain for XR_KHR_composition_layer_depth
    {
        XrSwapchainCreateInfo dswci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        dswci.usageFlags = XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        dswci.format = VK_FORMAT_D32_SFLOAT;
        dswci.sampleCount = 1;
        dswci.width = s.swapchainWidth;
        dswci.height = s.swapchainHeight;
        dswci.faceCount = 1;
        dswci.arraySize = s.eyeCount;
        dswci.mipCount = 1;

        // For MSRTSS, depth swapchain images also need the MSRTSS flag
        XrVulkanSwapchainCreateInfoMETA depthMetaInfo{XR_TYPE_VULKAN_SWAPCHAIN_CREATE_INFO_META};
        depthMetaInfo.additionalCreateFlags = 0;
        depthMetaInfo.additionalUsageFlags = 0;
        if (s.useMsrtss) {
            depthMetaInfo.additionalCreateFlags = VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT;
            dswci.next = &depthMetaInfo;
            LOGI("Depth swapchain: chaining MSRTSS flag");
        }

        XrResult dswResult = xrCreateSwapchain(s.session, &dswci, &s.depthSwapchain);
        if (dswResult != XR_SUCCESS) {
            LOGE("Failed to create depth swapchain (XrResult=%d)", dswResult);
            return false;
        }

        uint32_t depthImageCount = 0;
        xrEnumerateSwapchainImages(s.depthSwapchain, 0, &depthImageCount, nullptr);
        s.depthSwapchainImages.resize(depthImageCount);
        for (auto& img : s.depthSwapchainImages) { img.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR; img.next = nullptr; }
        xrEnumerateSwapchainImages(s.depthSwapchain, depthImageCount, &depthImageCount,
                                   reinterpret_cast<XrSwapchainImageBaseHeader*>(s.depthSwapchainImages.data()));
        LOGI("Depth swapchain created: %u images", depthImageCount);
    }

#if USE_SPACEWARP
    // Create motion vector swapchains
    {
        // MV color swapchain (RGBA16F)
        XrSwapchainCreateInfo mvSwci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        mvSwci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        mvSwci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        mvSwci.sampleCount = 1;
        mvSwci.width = s.mvWidth;
        mvSwci.height = s.mvHeight;
        mvSwci.faceCount = 1;
        mvSwci.arraySize = s.eyeCount;
        mvSwci.mipCount = 1;
        if (xrCreateSwapchain(s.session, &mvSwci, &s.mvSwapchain) != XR_SUCCESS) {
            LOGE("Failed to create MV color swapchain");
            return false;
        }

        uint32_t mvImageCount = 0;
        xrEnumerateSwapchainImages(s.mvSwapchain, 0, &mvImageCount, nullptr);
        s.mvSwapchainImages.resize(mvImageCount);
        for (auto& img : s.mvSwapchainImages) { img.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR; img.next = nullptr; }
        xrEnumerateSwapchainImages(s.mvSwapchain, mvImageCount, &mvImageCount,
                                   reinterpret_cast<XrSwapchainImageBaseHeader*>(s.mvSwapchainImages.data()));
        LOGI("MV color swapchain created: %ux%u, %u images, RGBA16F", s.mvWidth, s.mvHeight, mvImageCount);

        // MV depth swapchain (D24S8)
        XrSwapchainCreateInfo mvDswci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        mvDswci.usageFlags = XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        mvDswci.format = VK_FORMAT_D24_UNORM_S8_UINT;
        mvDswci.sampleCount = 1;
        mvDswci.width = s.mvWidth;
        mvDswci.height = s.mvHeight;
        mvDswci.faceCount = 1;
        mvDswci.arraySize = s.eyeCount;
        mvDswci.mipCount = 1;
        if (xrCreateSwapchain(s.session, &mvDswci, &s.mvDepthSwapchain) != XR_SUCCESS) {
            LOGE("Failed to create MV depth swapchain");
            return false;
        }

        uint32_t mvDepthImageCount = 0;
        xrEnumerateSwapchainImages(s.mvDepthSwapchain, 0, &mvDepthImageCount, nullptr);
        s.mvDepthSwapchainImages.resize(mvDepthImageCount);
        for (auto& img : s.mvDepthSwapchainImages) { img.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR; img.next = nullptr; }
        xrEnumerateSwapchainImages(s.mvDepthSwapchain, mvDepthImageCount, &mvDepthImageCount,
                                   reinterpret_cast<XrSwapchainImageBaseHeader*>(s.mvDepthSwapchainImages.data()));
        LOGI("MV depth swapchain created: %ux%u, %u images, D24S8", s.mvWidth, s.mvHeight, mvDepthImageCount);
    }
#endif

    // Allocate views
    s.views.resize(s.eyeCount);
    for (auto& v : s.views) { v.type = XR_TYPE_VIEW; v.next = nullptr; }
    s.projViews.resize(s.eyeCount);
    s.depthInfos.resize(s.eyeCount);

    return true;
}

// ============================================================================
// Vulkan rendering setup
// ============================================================================

static bool initVulkanRendering(AppState& s) {
    LOGI("Creating Vulkan rendering resources...");
    VkFormat colorFormat = VK_FORMAT_R8G8B8A8_SRGB;
    VkFormat depthFormat = VK_FORMAT_D32_SFLOAT;
    uint32_t W = s.swapchainWidth, H = s.swapchainHeight;

    // ---- Render pass ----
    constexpr uint32_t viewMask = 0b11;
    constexpr uint32_t correlationMask = 0b11;

    if (s.useMsrtss) {
        // ============================================================
        // MSRTSS PATH: VkRenderPassCreateInfo2 + VkSubpassDescription2
        // All attachments are 1x. Driver does MSAA in tile memory.
        // Only 2 attachments: color (swapchain) + depth. No resolve.
        // ============================================================
        LOGI("Creating MSRTSS render pass (multiview + %dx in tile memory)", s.msaaSamples);

        constexpr int MSRTSS_ATT_COUNT = USE_FOVEATION ? 3 : 2;
        VkAttachmentDescription2 att2[3] = {};
        // 0: Color (single-sampled swapchain image)
        att2[0].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
        att2[0].format = colorFormat;
        att2[0].samples = VK_SAMPLE_COUNT_1_BIT;
        att2[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att2[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att2[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att2[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        // 1: Depth (single-sampled, depth swapchain image — submitted to compositor)
        att2[1].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
        att2[1].format = depthFormat;
        att2[1].samples = VK_SAMPLE_COUNT_1_BIT;
        att2[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att2[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att2[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att2[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
#if USE_FOVEATION
        // 2: Fragment density map
        att2[2].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
        att2[2].format = VK_FORMAT_R8G8_UNORM;
        att2[2].samples = VK_SAMPLE_COUNT_1_BIT;
        att2[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att2[2].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att2[2].initialLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
        att2[2].finalLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
#endif

        VkAttachmentReference2 colorRef2{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
        colorRef2.attachment = 0;
        colorRef2.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorRef2.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;

        VkAttachmentReference2 depthRef2{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
        depthRef2.attachment = 1;
        depthRef2.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthRef2.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;

        // MSRTSS info chains into subpass pNext
        VkMultisampledRenderToSingleSampledInfoEXT msrtssInfo{
            VK_STRUCTURE_TYPE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_INFO_EXT};
        msrtssInfo.multisampledRenderToSingleSampledEnable = VK_TRUE;
        msrtssInfo.rasterizationSamples = s.msaaSamples;

        VkSubpassDescription2 subpass2{VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2};
        subpass2.pNext = &msrtssInfo;
        subpass2.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass2.colorAttachmentCount = 1;
        subpass2.pColorAttachments = &colorRef2;
        subpass2.pDepthStencilAttachment = &depthRef2;
        subpass2.pResolveAttachments = nullptr;
        subpass2.viewMask = viewMask;

        VkSubpassDependency2 deps2[2] = {};
        deps2[0].sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2;
        deps2[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        deps2[0].dstSubpass = 0;
        deps2[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        deps2[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        deps2[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        deps2[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
        deps2[1].sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2;
        deps2[1].srcSubpass = 0;
        deps2[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        deps2[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        deps2[1].dstStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        deps2[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        deps2[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

        VkRenderPassCreateInfo2 rpci2{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
        rpci2.attachmentCount = MSRTSS_ATT_COUNT;
        rpci2.pAttachments = att2;
        rpci2.subpassCount = 1;
        rpci2.pSubpasses = &subpass2;
        rpci2.dependencyCount = 2;
        rpci2.pDependencies = deps2;
        rpci2.correlatedViewMaskCount = 1;
        rpci2.pCorrelatedViewMasks = &correlationMask;

#if USE_FOVEATION
        VkRenderPassFragmentDensityMapCreateInfoEXT fdmRpInfo{
            VK_STRUCTURE_TYPE_RENDER_PASS_FRAGMENT_DENSITY_MAP_CREATE_INFO_EXT};
        fdmRpInfo.fragmentDensityMapAttachment.attachment = 2;
        fdmRpInfo.fragmentDensityMapAttachment.layout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
        fdmRpInfo.pNext = rpci2.pNext;
        rpci2.pNext = &fdmRpInfo;
#endif

        // Load vkCreateRenderPass2 dynamically (Vulkan 1.2 core, or VK_KHR_create_renderpass2)
        auto pfnCreateRenderPass2 = reinterpret_cast<PFN_vkCreateRenderPass2>(
            vkGetDeviceProcAddr(s.vkDevice, "vkCreateRenderPass2"));
        if (!pfnCreateRenderPass2) {
            pfnCreateRenderPass2 = reinterpret_cast<PFN_vkCreateRenderPass2>(
                vkGetDeviceProcAddr(s.vkDevice, "vkCreateRenderPass2KHR"));
        }
        if (!pfnCreateRenderPass2) {
            LOGE("Neither vkCreateRenderPass2 nor vkCreateRenderPass2KHR available");
            s.useMsrtss = false;
        }
        VkResult rpResult = pfnCreateRenderPass2 ?
            pfnCreateRenderPass2(s.vkDevice, &rpci2, nullptr, &s.renderPass) : VK_ERROR_UNKNOWN;
        if (rpResult != VK_SUCCESS) {
            LOGE("MSRTSS render pass creation FAILED (VkResult=%d) — falling back to traditional", rpResult);
            s.useMsrtss = false;
            // Fall through to traditional path below
        } else {
            LOGI("*** MSRTSS render pass created! multiview + %dx MSAA in tile memory ***", s.msaaSamples);
        }
    }

    if (!s.useMsrtss) {
        if (s.msaaSamples == VK_SAMPLE_COUNT_1_BIT) {
            // ============================================================
            // NO MSAA PATH: 2 attachments (color + depth), both 1x
            // ============================================================
            LOGI("Creating render pass (multiview, no MSAA)");

            constexpr int NOMSAA_ATT_COUNT = USE_FOVEATION ? 3 : 2;
            VkAttachmentDescription attachments[3] = {};
            attachments[0].format = colorFormat;
            attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
            attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            attachments[1].format = depthFormat;
            attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
            attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

            VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &colorRef;
            subpass.pDepthStencilAttachment = &depthRef;

            VkRenderPassMultiviewCreateInfo multiviewCI{VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO};
            multiviewCI.subpassCount = 1;
            multiviewCI.pViewMasks = &viewMask;
            multiviewCI.correlationMaskCount = 1;
            multiviewCI.pCorrelationMasks = &correlationMask;

            VkSubpassDependency deps[2] = {};
            deps[0].srcSubpass = VK_SUBPASS_EXTERNAL; deps[0].dstSubpass = 0;
            deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
            deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
            deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            deps[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
            deps[1].srcSubpass = 0; deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
            deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            deps[1].dstStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            deps[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

#if USE_FOVEATION
            attachments[2].format = VK_FORMAT_R8G8_UNORM;
            attachments[2].samples = VK_SAMPLE_COUNT_1_BIT;
            attachments[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[2].initialLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
            attachments[2].finalLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;

            VkRenderPassFragmentDensityMapCreateInfoEXT fdmRpInfo{
                VK_STRUCTURE_TYPE_RENDER_PASS_FRAGMENT_DENSITY_MAP_CREATE_INFO_EXT};
            fdmRpInfo.fragmentDensityMapAttachment.attachment = 2;
            fdmRpInfo.fragmentDensityMapAttachment.layout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
            multiviewCI.pNext = &fdmRpInfo;
#endif

            VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            rpci.pNext = &multiviewCI;
            rpci.attachmentCount = NOMSAA_ATT_COUNT; rpci.pAttachments = attachments;
            rpci.subpassCount = 1; rpci.pSubpasses = &subpass;
            rpci.dependencyCount = 2; rpci.pDependencies = deps;
            if (vkCreateRenderPass(s.vkDevice, &rpci, nullptr, &s.renderPass) != VK_SUCCESS) {
                LOGE("Failed to create render pass");
                return false;
            }
            LOGI("Render pass created (multiview, no MSAA)");
        } else {
            // ============================================================
            // EXPLICIT MSAA PATH: 4 attachments via RenderPass2
            //   0: MSAA color (transient)
            //   1: MSAA depth (transient)
            //   2: Color resolve target (swapchain)
            //   3: Depth resolve target (depth swapchain, for compositor)
            // Uses VkSubpassDescriptionDepthStencilResolve for inline depth resolve
            // ============================================================
            LOGI("Creating explicit MSAA render pass (multiview + %dx + depth resolve)", s.msaaSamples);

            constexpr int EXPLICIT_ATT_COUNT = USE_FOVEATION ? 5 : 4;
            VkAttachmentDescription2 att2[5] = {};
            // 0: MSAA color (transient)
            att2[0].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
            att2[0].format = colorFormat;
            att2[0].samples = s.msaaSamples;
            att2[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            att2[0].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att2[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            att2[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            // 1: MSAA depth (transient)
            att2[1].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
            att2[1].format = depthFormat;
            att2[1].samples = s.msaaSamples;
            att2[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            att2[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att2[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            att2[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            // 2: Color resolve (swapchain image, 1x)
            att2[2].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
            att2[2].format = colorFormat;
            att2[2].samples = VK_SAMPLE_COUNT_1_BIT;
            att2[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att2[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            att2[2].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            att2[2].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            // 3: Depth resolve (depth swapchain image, 1x — submitted to compositor)
            att2[3].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
            att2[3].format = depthFormat;
            att2[3].samples = VK_SAMPLE_COUNT_1_BIT;
            att2[3].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att2[3].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            att2[3].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            att2[3].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
#if USE_FOVEATION
            att2[4].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
            att2[4].format = VK_FORMAT_R8G8_UNORM;
            att2[4].samples = VK_SAMPLE_COUNT_1_BIT;
            att2[4].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att2[4].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att2[4].initialLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
            att2[4].finalLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
#endif

            VkAttachmentReference2 colorRef2{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
            colorRef2.attachment = 0;
            colorRef2.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            colorRef2.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;

            VkAttachmentReference2 depthRef2{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
            depthRef2.attachment = 1;
            depthRef2.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            depthRef2.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;

            VkAttachmentReference2 colorResolveRef2{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
            colorResolveRef2.attachment = 2;
            colorResolveRef2.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            colorResolveRef2.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;

            VkAttachmentReference2 depthResolveRef2{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
            depthResolveRef2.attachment = 3;
            depthResolveRef2.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            depthResolveRef2.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;

            // Depth resolve info — chains into subpass pNext
            VkSubpassDescriptionDepthStencilResolve depthResolveInfo{
                VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE};
            depthResolveInfo.depthResolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
            depthResolveInfo.stencilResolveMode = VK_RESOLVE_MODE_NONE;
            depthResolveInfo.pDepthStencilResolveAttachment = &depthResolveRef2;

            VkSubpassDescription2 subpass2{VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2};
            subpass2.pNext = &depthResolveInfo;
            subpass2.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass2.colorAttachmentCount = 1;
            subpass2.pColorAttachments = &colorRef2;
            subpass2.pDepthStencilAttachment = &depthRef2;
            subpass2.pResolveAttachments = &colorResolveRef2;
            subpass2.viewMask = viewMask;

            VkSubpassDependency2 deps2[2] = {};
            deps2[0].sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2;
            deps2[0].srcSubpass = VK_SUBPASS_EXTERNAL; deps2[0].dstSubpass = 0;
            deps2[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
            deps2[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
            deps2[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            deps2[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
            deps2[1].sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2;
            deps2[1].srcSubpass = 0; deps2[1].dstSubpass = VK_SUBPASS_EXTERNAL;
            deps2[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            deps2[1].dstStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            deps2[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            deps2[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

            VkRenderPassCreateInfo2 rpci2{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
#if USE_FOVEATION
            VkRenderPassFragmentDensityMapCreateInfoEXT fdmRpInfo{
                VK_STRUCTURE_TYPE_RENDER_PASS_FRAGMENT_DENSITY_MAP_CREATE_INFO_EXT};
            fdmRpInfo.fragmentDensityMapAttachment.attachment = 4;
            fdmRpInfo.fragmentDensityMapAttachment.layout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
            rpci2.pNext = &fdmRpInfo;
#endif
            rpci2.attachmentCount = EXPLICIT_ATT_COUNT; rpci2.pAttachments = att2;
            rpci2.subpassCount = 1; rpci2.pSubpasses = &subpass2;
            rpci2.dependencyCount = 2; rpci2.pDependencies = deps2;
            rpci2.correlatedViewMaskCount = 1;
            rpci2.pCorrelatedViewMasks = &correlationMask;

            auto pfnCreateRenderPass2 = reinterpret_cast<PFN_vkCreateRenderPass2>(
                vkGetDeviceProcAddr(s.vkDevice, "vkCreateRenderPass2"));
            if (!pfnCreateRenderPass2)
                pfnCreateRenderPass2 = reinterpret_cast<PFN_vkCreateRenderPass2>(
                    vkGetDeviceProcAddr(s.vkDevice, "vkCreateRenderPass2KHR"));
            if (!pfnCreateRenderPass2 ||
                pfnCreateRenderPass2(s.vkDevice, &rpci2, nullptr, &s.renderPass) != VK_SUCCESS) {
                LOGE("Failed to create explicit MSAA render pass with depth resolve");
                return false;
            }
            LOGI("Render pass created (multiview + %dx MSAA + depth resolve, optimized)", s.msaaSamples);
        }
    }

    // ---- Images + framebuffers ----
    uint32_t imageCount = static_cast<uint32_t>(s.swapchainImages.size());
    s.swapchainImageViews.resize(imageCount);
    s.depthSwapchainImageViews.resize(imageCount);
    s.framebuffers.resize(imageCount);

    // Create image views for depth swapchain images (used by all modes for compositor submission)
    for (uint32_t i = 0; i < imageCount; i++) {
        VkImageViewCreateInfo divci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        divci.image = s.depthSwapchainImages[i].image;
        divci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        divci.format = depthFormat;
        divci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, s.eyeCount};
        vkCreateImageView(s.vkDevice, &divci, nullptr, &s.depthSwapchainImageViews[i]);
    }

#if USE_FOVEATION
    // Check if runtime provided FDM images (null = compositor-only foveation)
    bool hasFdmImages = (imageCount > 0 && s.foveationImages[0].image != VK_NULL_HANDLE);
    if (hasFdmImages) {
        s.foveationImageViews.resize(imageCount);
        for (uint32_t i = 0; i < imageCount; i++) {
            VkImageViewCreateInfo fivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            fivci.image = s.foveationImages[i].image;
            fivci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            fivci.format = VK_FORMAT_R8G8_UNORM;
            fivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, s.eyeCount};
            if (vkCreateImageView(s.vkDevice, &fivci, nullptr, &s.foveationImageViews[i]) != VK_SUCCESS) {
                LOGE("Failed to create foveation image view %u", i);
                return false;
            }
        }
        LOGI("FDM images available: %ux%u — using render pass FDM attachment", s.foveationWidth, s.foveationHeight);
    } else {
        // Runtime didn't provide FDM VkImages — create our own manually
        // FDM texel size on Adreno: min 8x8, max 32x32. Use 32x32.
        s.foveationWidth = (W + 31) / 32;
        s.foveationHeight = (H + 31) / 32;
        LOGI("Creating manual FDM image: %ux%u (for %ux%u render target, 32x32 texels)",
             s.foveationWidth, s.foveationHeight, W, H);

        // Create the FDM image (single image, shared across swapchain images)
        VkImageCreateInfo fdmCI{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        fdmCI.imageType = VK_IMAGE_TYPE_2D;
        fdmCI.format = VK_FORMAT_R8G8_UNORM;
        fdmCI.extent = {s.foveationWidth, s.foveationHeight, 1};
        fdmCI.mipLevels = 1;
        fdmCI.arrayLayers = s.eyeCount; // multiview: one layer per eye
        fdmCI.samples = VK_SAMPLE_COUNT_1_BIT;
        fdmCI.tiling = VK_IMAGE_TILING_LINEAR; // need host access to fill it
        fdmCI.usage = VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT;
        fdmCI.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        fdmCI.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(s.vkDevice, &fdmCI, nullptr, &s.fdmImage) != VK_SUCCESS) {
            LOGE("Failed to create manual FDM image");
            return false;
        }

        VkMemoryRequirements fdmReq;
        vkGetImageMemoryRequirements(s.vkDevice, s.fdmImage, &fdmReq);
        VkMemoryAllocateInfo fdmAI{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        fdmAI.allocationSize = fdmReq.size;
        fdmAI.memoryTypeIndex = findMemoryType(s.vkPhysicalDevice, fdmReq.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        vkAllocateMemory(s.vkDevice, &fdmAI, nullptr, &s.fdmMemory);
        vkBindImageMemory(s.vkDevice, s.fdmImage, s.fdmMemory, 0);

        // Fill the density map: full density in center, reduced at edges
        // R = X density, G = Y density. 255 = full, lower = reduced.
        {
            void* data;
            vkMapMemory(s.vkDevice, s.fdmMemory, 0, fdmReq.size, 0, &data);

            // Get the actual row pitch from the driver
            VkImageSubresource subres{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
            VkSubresourceLayout layout;
            vkGetImageSubresourceLayout(s.vkDevice, s.fdmImage, &subres, &layout);

            for (uint32_t layer = 0; layer < s.eyeCount; layer++) {
                // Offset center nose-ward: left eye shifts right (+), right eye shifts left (-)
                float eyeOffsetX = (layer == 0) ? 0.1f : -0.1f;

                uint8_t* layerBase = static_cast<uint8_t*>(data) + layer * layout.arrayPitch;
                for (uint32_t y = 0; y < s.foveationHeight; y++) {
                    uint8_t* row = layerBase + y * layout.rowPitch;
                    for (uint32_t x = 0; x < s.foveationWidth; x++) {
                        // Distance from optical center (nose-ward offset per eye)
                        float fx = (float)x / (float)s.foveationWidth * 2.0f - 1.0f - eyeOffsetX;
                        float fy = (float)y / (float)s.foveationHeight * 2.0f - 1.0f;
                        float dist = sqrtf(fx * fx + fy * fy);

                        // Smooth radial falloff: full at center, 25% at edges
                        float density = fmaxf(0.25f, 1.0f - dist * 0.75f);

                        uint8_t val = static_cast<uint8_t>(density * 255.0f);
                        row[x * 2 + 0] = val; // R = X density
                        row[x * 2 + 1] = val; // G = Y density
                    }
                }
            }
            vkUnmapMemory(s.vkDevice, s.fdmMemory);
        }

        // Create image view
        VkImageViewCreateInfo fdmVCI{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        fdmVCI.image = s.fdmImage;
        fdmVCI.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        fdmVCI.format = VK_FORMAT_R8G8_UNORM;
        fdmVCI.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, s.eyeCount};
        if (vkCreateImageView(s.vkDevice, &fdmVCI, nullptr, &s.fdmView) != VK_SUCCESS) {
            LOGE("Failed to create manual FDM image view");
            return false;
        }

        hasFdmImages = true;
        s.hasFdmImages = true;
        // Transition FDM image to FRAGMENT_DENSITY_MAP_OPTIMAL layout
        {
            VkCommandPool tmpPool;
            VkCommandPoolCreateInfo tmpPCI{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            tmpPCI.queueFamilyIndex = s.queueFamilyIndex;
            vkCreateCommandPool(s.vkDevice, &tmpPCI, nullptr, &tmpPool);

            VkCommandBuffer tmpCmd;
            VkCommandBufferAllocateInfo tmpAI{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            tmpAI.commandPool = tmpPool;
            tmpAI.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            tmpAI.commandBufferCount = 1;
            vkAllocateCommandBuffers(s.vkDevice, &tmpAI, &tmpCmd);

            VkCommandBufferBeginInfo tmpBI{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            tmpBI.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(tmpCmd, &tmpBI);

            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = s.fdmImage;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, s.eyeCount};
            barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_FRAGMENT_DENSITY_MAP_READ_BIT_EXT;

            vkCmdPipelineBarrier(tmpCmd,
                VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_DENSITY_PROCESS_BIT_EXT,
                0, 0, nullptr, 0, nullptr, 1, &barrier);

            vkEndCommandBuffer(tmpCmd);

            VkSubmitInfo tmpSI{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            tmpSI.commandBufferCount = 1;
            tmpSI.pCommandBuffers = &tmpCmd;
            vkQueueSubmit(s.vkQueue, 1, &tmpSI, VK_NULL_HANDLE);
            vkQueueWaitIdle(s.vkQueue);
            vkFreeCommandBuffers(s.vkDevice, tmpPool, 1, &tmpCmd);
            vkDestroyCommandPool(s.vkDevice, tmpPool, nullptr);
        }

        LOGI("Manual FDM created: center=full, mid=50%%, edge=25%% density");
    }
#else
    constexpr bool hasFdmImages = false;
#endif

    // Create MSAA images (only for explicit MSAA path)
    if (!s.useMsrtss && s.msaaSamples != VK_SAMPLE_COUNT_1_BIT) {
        createImage(s, W, H, s.eyeCount, colorFormat, s.msaaSamples,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                    s.msaaColorImage, s.msaaColorMemory, s.msaaColorView, 0, true);
        createImage(s, W, H, s.eyeCount, depthFormat, s.msaaSamples,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT,
                    s.depthImage, s.depthMemory, s.depthView, 0, true);
    }

    // Create framebuffers per swapchain image
    for (uint32_t i = 0; i < imageCount; i++) {
        VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivci.image = s.swapchainImages[i].image;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        ivci.format = colorFormat;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, s.eyeCount};
        vkCreateImageView(s.vkDevice, &ivci, nullptr, &s.swapchainImageViews[i]);

        VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fbci.renderPass = s.renderPass;
        fbci.width = W; fbci.height = H; fbci.layers = 1;

        // Get FDM view for this swapchain image
#if USE_FOVEATION
        VkImageView fdmViewForFB = (!s.foveationImageViews.empty())
            ? s.foveationImageViews[i]  // runtime-provided per-image
            : s.fdmView;               // manual shared FDM
#endif

        if (s.useMsrtss || s.msaaSamples == VK_SAMPLE_COUNT_1_BIT) {
#if USE_FOVEATION
            VkImageView fbAtt[3] = {s.swapchainImageViews[i], s.depthSwapchainImageViews[i], fdmViewForFB};
            fbci.attachmentCount = 3;
#else
            VkImageView fbAtt[2] = {s.swapchainImageViews[i], s.depthSwapchainImageViews[i]};
            fbci.attachmentCount = 2;
#endif
            fbci.pAttachments = fbAtt;
            if (vkCreateFramebuffer(s.vkDevice, &fbci, nullptr, &s.framebuffers[i]) != VK_SUCCESS) {
                LOGE("Framebuffer %u creation FAILED", i);
                return false;
            }
        } else {
#if USE_FOVEATION
            VkImageView fbAtt[5] = {s.msaaColorView, s.depthView,
                                    s.swapchainImageViews[i], s.depthSwapchainImageViews[i], fdmViewForFB};
            fbci.attachmentCount = 5;
#else
            VkImageView fbAtt[4] = {s.msaaColorView, s.depthView,
                                    s.swapchainImageViews[i], s.depthSwapchainImageViews[i]};
            fbci.attachmentCount = 4;
#endif
            fbci.pAttachments = fbAtt;
            if (vkCreateFramebuffer(s.vkDevice, &fbci, nullptr, &s.framebuffers[i]) != VK_SUCCESS) {
                LOGE("Framebuffer %u creation FAILED", i);
                return false;
            }
        }
    }
    LOGI("Created %u framebuffers (%s)", imageCount,
         s.useMsrtss ? "MSRTSS, 2 att" :
         s.msaaSamples == VK_SAMPLE_COUNT_1_BIT ? "no MSAA, 2 att" : "explicit MSAA+depth resolve, 4 att");

    // ---- Descriptor set layout + pipeline layout ----
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;

    VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dslci.bindingCount = 1;
    dslci.pBindings = &binding;
    vkCreateDescriptorSetLayout(s.vkDevice, &dslci, nullptr, &s.descriptorSetLayout);

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(Mat4); // world matrix

    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &s.descriptorSetLayout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pushRange;
    vkCreatePipelineLayout(s.vkDevice, &plci, nullptr, &s.pipelineLayout);

    // ---- Graphics pipeline ----
    VkShaderModule vertModule = createShaderModule(s.vkDevice, tri_vert_spv, tri_vert_spv_len);
    VkShaderModule fragModule = createShaderModule(s.vkDevice, tri_frag_spv, tri_frag_spv_len);

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertModule;
    stages[0].pName = "main";
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragModule;
    stages[1].pName = "main";

    VkVertexInputBindingDescription vertBinding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription vertAttrs[3] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
        {2, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, color)},
    };
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &vertBinding;
    vertexInput.vertexAttributeDescriptionCount = 3;
    vertexInput.pVertexAttributeDescriptions = vertAttrs;

    VkPipelineInputAssemblyStateCreateInfo inputAsm{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    inputAsm.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rasterizer{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.lineWidth = 1.0f;
    rasterizer.cullMode = VK_CULL_MODE_NONE;

    VkPipelineMultisampleStateCreateInfo multisampling{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisampling.rasterizationSamples = s.msaaSamples;

    VkPipelineDepthStencilStateCreateInfo depthStencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_TRUE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;

    VkPipelineColorBlendAttachmentState colorBlend{};
    colorBlend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blending.attachmentCount = 1;
    blending.pAttachments = &colorBlend;

    VkDynamicState dynStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynState.dynamicStateCount = 2;
    dynState.pDynamicStates = dynStates;

    VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vertexInput;
    gpci.pInputAssemblyState = &inputAsm;
    gpci.pViewportState = &viewportState;
    gpci.pRasterizationState = &rasterizer;
    gpci.pMultisampleState = &multisampling;
    gpci.pDepthStencilState = &depthStencil;
    gpci.pColorBlendState = &blending;
    gpci.pDynamicState = &dynState;
    gpci.layout = s.pipelineLayout;
    gpci.renderPass = s.renderPass;
    if (vkCreateGraphicsPipelines(s.vkDevice, nullptr, 1, &gpci, nullptr, &s.pipeline) != VK_SUCCESS) {
        LOGE("Failed to create graphics pipeline");
        return false;
    }
    vkDestroyShaderModule(s.vkDevice, vertModule, nullptr);
    vkDestroyShaderModule(s.vkDevice, fragModule, nullptr);
    LOGI("Graphics pipeline created");

    // ---- Load OBJ models from Android assets ----
    {
        AAssetManager* mgr = s.app->activity->assetManager;
        std::vector<Vertex> allVertices;

        // Grid (colored from normals) — model 0
        loadObjModel(mgr, "Grid.obj", allVertices, s.models, 1, 1, 1, true);
        s.models.back().worldMatrix = mat4Identity();

        // Ruins (white) — model 1
        loadObjModel(mgr, "Ruins.obj", allVertices, s.models, 1, 1, 1);
        s.models.back().worldMatrix = mat4Identity();

        // Car left — model 2
        loadObjModel(mgr, "Car.obj", allVertices, s.models, 1, 1, 1);
        s.models.back().worldMatrix = mat4Multiply(
            mat4Translate(-3.5f, 0.0f, -7.0f), mat4RotateY(75.0f * 3.14159f / 180.0f));

        // Car right — model 3 (reuse car vertices)
        {
            Model m = s.models.back(); // same geometry as car left
            m.worldMatrix = mat4Multiply(
                mat4Translate(8.0f, 0.0f, -15.0f), mat4RotateY(-15.0f * 3.14159f / 180.0f));
            s.models.push_back(m);
        }

        // Beetle — model 4
        loadObjModel(mgr, "Beetle.obj", allVertices, s.models, 1, 1, 1);
        s.models.back().worldMatrix = mat4Multiply(
            mat4Translate(-3.5f, 0.0f, -0.5f), mat4RotateY(-125.0f * 3.14159f / 180.0f));

        // Bike — model 5
        loadObjModel(mgr, "Bike.obj", allVertices, s.models, 1, 1, 1);
        s.models.back().worldMatrix = mat4Multiply(
            mat4Translate(0.5f, 0.0f, -4.5f), mat4RotateY(0.0f));

        // Logo — model 6
        loadObjModel(mgr, "Logo.obj", allVertices, s.models, 1, 1, 1);
        s.models.back().worldMatrix = mat4Translate(0.0f, 3.0f, -10.0f);

        // Instance the scene in a 3x3 grid to stress the GPU
        {
            size_t baseModelCount = s.models.size();
            float spacing = 60.0f; // meters between copies
            for (int gx = -1; gx <= 1; gx++) {
                for (int gz = -1; gz <= 1; gz++) {
                    if (gx == 0 && gz == 0) continue; // skip center (already placed)
                    Mat4 offset = mat4Translate(gx * spacing, 0.0f, gz * spacing);
                    for (size_t i = 0; i < baseModelCount; i++) {
                        Model m = s.models[i];
                        m.worldMatrix = mat4Multiply(offset, m.worldMatrix);
                        s.models.push_back(m);
                    }
                }
            }
            LOGI("Instanced scene: %zu base models x 9 copies = %zu draw calls",
                 baseModelCount, s.models.size());
        }

        // Generate 30 helix spheres (animated, added after instancing so they don't duplicate)
        {
            s.helixStartIndex = static_cast<uint32_t>(s.models.size());
            uint32_t sphereFirstVertex = static_cast<uint32_t>(allVertices.size());
            float sphereR, sphereG, sphereB;
            hsvToRgb(0.0f, sphereR, sphereG, sphereB); // placeholder color
            generateIcosphere(allVertices, 0.15f, 1, 1, 1); // white placeholder, colored per-sphere
            uint32_t sphereVertCount = static_cast<uint32_t>(allVertices.size()) - sphereFirstVertex;

            // Re-generate with per-sphere colors
            allVertices.resize(sphereFirstVertex); // trim placeholder
            for (uint32_t i = 0; i < s.HELIX_COUNT; i++) {
                float r, g, b;
                hsvToRgb(static_cast<float>(i) / s.HELIX_COUNT, r, g, b);
                uint32_t fv = static_cast<uint32_t>(allVertices.size());
                generateIcosphere(allVertices, 0.15f, r, g, b);
                Model m{};
                m.firstVertex = fv;
                m.vertexCount = sphereVertCount;
                m.worldMatrix = mat4Identity(); // updated per-frame
                s.models.push_back(m);
            }
            LOGI("Helix spheres: %u spheres, %u verts each, models[%u..%zu]",
                 s.HELIX_COUNT, sphereVertCount, s.helixStartIndex, s.models.size() - 1);
        }

        s.totalVertices = static_cast<uint32_t>(allVertices.size());
        LOGI("Total scene: %u unique vertices, %zu draw calls",
             s.totalVertices, s.models.size());

        // Upload to GPU
        VkDeviceSize vertSize = allVertices.size() * sizeof(Vertex);
        VkBufferCreateInfo vbci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        vbci.size = vertSize;
        vbci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        vkCreateBuffer(s.vkDevice, &vbci, nullptr, &s.vertexBuffer);
        VkMemoryRequirements vbReq;
        vkGetBufferMemoryRequirements(s.vkDevice, s.vertexBuffer, &vbReq);
        VkMemoryAllocateInfo vbai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        vbai.allocationSize = vbReq.size;
        vbai.memoryTypeIndex = findMemoryType(s.vkPhysicalDevice, vbReq.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        vkAllocateMemory(s.vkDevice, &vbai, nullptr, &s.vertexMemory);
        vkBindBufferMemory(s.vkDevice, s.vertexBuffer, s.vertexMemory, 0);
        void* vbData;
        vkMapMemory(s.vkDevice, s.vertexMemory, 0, vertSize, 0, &vbData);
        memcpy(vbData, allVertices.data(), vertSize);
        vkUnmapMemory(s.vkDevice, s.vertexMemory);
    }

    // ---- Uniform buffer (2 mat4 for view-projection) ----
    VkBufferCreateInfo ubci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ubci.size = 2 * sizeof(Mat4);
    ubci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    vkCreateBuffer(s.vkDevice, &ubci, nullptr, &s.uniformBuffer);
    VkMemoryRequirements ubReq;
    vkGetBufferMemoryRequirements(s.vkDevice, s.uniformBuffer, &ubReq);
    VkMemoryAllocateInfo ubai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ubai.allocationSize = ubReq.size;
    ubai.memoryTypeIndex = findMemoryType(s.vkPhysicalDevice, ubReq.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    vkAllocateMemory(s.vkDevice, &ubai, nullptr, &s.uniformMemory);
    vkBindBufferMemory(s.vkDevice, s.uniformBuffer, s.uniformMemory, 0);
    vkMapMemory(s.vkDevice, s.uniformMemory, 0, 2 * sizeof(Mat4), 0, &s.uniformMapped);

    // ---- Descriptor pool + set ----
    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpci.maxSets = 1;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &poolSize;
    vkCreateDescriptorPool(s.vkDevice, &dpci, nullptr, &s.descriptorPool);

    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dsai.descriptorPool = s.descriptorPool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &s.descriptorSetLayout;
    vkAllocateDescriptorSets(s.vkDevice, &dsai, &s.descriptorSet);

    VkDescriptorBufferInfo dbi{s.uniformBuffer, 0, 2 * sizeof(Mat4)};
    VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wds.dstSet = s.descriptorSet;
    wds.dstBinding = 0;
    wds.descriptorCount = 1;
    wds.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    wds.pBufferInfo = &dbi;
    vkUpdateDescriptorSets(s.vkDevice, 1, &wds, 0, nullptr);

    // ---- SpaceWarp: MV render pass, pipeline, framebuffers ----
#if USE_SPACEWARP
    {
        LOGI("Creating SpaceWarp MV rendering resources...");
        VkFormat mvColorFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
        VkFormat mvDepthFormat = VK_FORMAT_D24_UNORM_S8_UINT;
        constexpr uint32_t mvViewMask = 0b11;
        constexpr uint32_t mvCorrelationMask = 0b11;

        // MV render pass: 2 attachments (color RGBA16F + depth D24S8), multiview, no MSAA
        VkAttachmentDescription mvAtt[2] = {};
        mvAtt[0].format = mvColorFormat;
        mvAtt[0].samples = VK_SAMPLE_COUNT_1_BIT;
        mvAtt[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        mvAtt[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        mvAtt[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        mvAtt[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        mvAtt[1].format = mvDepthFormat;
        mvAtt[1].samples = VK_SAMPLE_COUNT_1_BIT;
        mvAtt[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        mvAtt[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        mvAtt[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        mvAtt[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        VkAttachmentReference mvColorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference mvDepthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

        VkSubpassDescription mvSubpass{};
        mvSubpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        mvSubpass.colorAttachmentCount = 1;
        mvSubpass.pColorAttachments = &mvColorRef;
        mvSubpass.pDepthStencilAttachment = &mvDepthRef;

        VkRenderPassMultiviewCreateInfo mvMultiviewCI{VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO};
        mvMultiviewCI.subpassCount = 1;
        mvMultiviewCI.pViewMasks = &mvViewMask;
        mvMultiviewCI.correlationMaskCount = 1;
        mvMultiviewCI.pCorrelationMasks = &mvCorrelationMask;

        VkSubpassDependency mvDeps[2] = {};
        mvDeps[0].srcSubpass = VK_SUBPASS_EXTERNAL; mvDeps[0].dstSubpass = 0;
        mvDeps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        mvDeps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        mvDeps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        mvDeps[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
        mvDeps[1].srcSubpass = 0; mvDeps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        mvDeps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        mvDeps[1].dstStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        mvDeps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        mvDeps[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

        VkRenderPassCreateInfo mvRpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        mvRpci.pNext = &mvMultiviewCI;
        mvRpci.attachmentCount = 2;
        mvRpci.pAttachments = mvAtt;
        mvRpci.subpassCount = 1;
        mvRpci.pSubpasses = &mvSubpass;
        mvRpci.dependencyCount = 2;
        mvRpci.pDependencies = mvDeps;
        if (vkCreateRenderPass(s.vkDevice, &mvRpci, nullptr, &s.mvRenderPass) != VK_SUCCESS) {
            LOGE("Failed to create MV render pass");
            return false;
        }
        LOGI("MV render pass created (multiview, no MSAA)");

        // MV image views + framebuffers
        uint32_t mvImageCount = static_cast<uint32_t>(s.mvSwapchainImages.size());
        s.mvImageViews.resize(mvImageCount);
        s.mvDepthImageViews.resize(mvImageCount);
        s.mvFramebuffers.resize(mvImageCount);
        for (uint32_t i = 0; i < mvImageCount; i++) {
            VkImageViewCreateInfo mvCvci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            mvCvci.image = s.mvSwapchainImages[i].image;
            mvCvci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            mvCvci.format = mvColorFormat;
            mvCvci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, s.eyeCount};
            vkCreateImageView(s.vkDevice, &mvCvci, nullptr, &s.mvImageViews[i]);

            VkImageViewCreateInfo mvDvci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            mvDvci.image = s.mvDepthSwapchainImages[i].image;
            mvDvci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            mvDvci.format = mvDepthFormat;
            mvDvci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, s.eyeCount};
            vkCreateImageView(s.vkDevice, &mvDvci, nullptr, &s.mvDepthImageViews[i]);

            VkImageView mvFbAtt[2] = {s.mvImageViews[i], s.mvDepthImageViews[i]};
            VkFramebufferCreateInfo mvFbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            mvFbci.renderPass = s.mvRenderPass;
            mvFbci.attachmentCount = 2;
            mvFbci.pAttachments = mvFbAtt;
            mvFbci.width = s.mvWidth;
            mvFbci.height = s.mvHeight;
            mvFbci.layers = 1; // multiview handles layers
            if (vkCreateFramebuffer(s.vkDevice, &mvFbci, nullptr, &s.mvFramebuffers[i]) != VK_SUCCESS) {
                LOGE("Failed to create MV framebuffer %u", i);
                return false;
            }
        }
        LOGI("MV framebuffers created: %u x %ux%u", mvImageCount, s.mvWidth, s.mvHeight);

        // MV descriptor set layout: binding 0 = current VP, binding 1 = prev VP
        VkDescriptorSetLayoutBinding mvBindings[2] = {};
        mvBindings[0].binding = 0;
        mvBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        mvBindings[0].descriptorCount = 1;
        mvBindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        mvBindings[1].binding = 1;
        mvBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        mvBindings[1].descriptorCount = 1;
        mvBindings[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        VkDescriptorSetLayoutCreateInfo mvDslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        mvDslci.bindingCount = 2;
        mvDslci.pBindings = mvBindings;
        vkCreateDescriptorSetLayout(s.vkDevice, &mvDslci, nullptr, &s.mvDescriptorSetLayout);

        // MV pipeline layout: 128 bytes push constants (2x mat4)
        VkPushConstantRange mvPushRange{};
        mvPushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        mvPushRange.offset = 0;
        mvPushRange.size = 2 * sizeof(Mat4); // current + prev world matrix
        VkPipelineLayoutCreateInfo mvPlci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        mvPlci.setLayoutCount = 1;
        mvPlci.pSetLayouts = &s.mvDescriptorSetLayout;
        mvPlci.pushConstantRangeCount = 1;
        mvPlci.pPushConstantRanges = &mvPushRange;
        vkCreatePipelineLayout(s.vkDevice, &mvPlci, nullptr, &s.mvPipelineLayout);

        // MV graphics pipeline
        VkShaderModule mvVertModule = createShaderModule(s.vkDevice, tri_mv_vert_spv, tri_mv_vert_spv_len);
        VkShaderModule mvFragModule = createShaderModule(s.vkDevice, tri_mv_frag_spv, tri_mv_frag_spv_len);

        VkPipelineShaderStageCreateInfo mvStages[2] = {};
        mvStages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        mvStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        mvStages[0].module = mvVertModule;
        mvStages[0].pName = "main";
        mvStages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        mvStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        mvStages[1].module = mvFragModule;
        mvStages[1].pName = "main";

        // Reuse vertex input from main pipeline
        VkVertexInputBindingDescription mvVertBinding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription mvVertAttrs[3] = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
            {2, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, color)},
        };
        VkPipelineVertexInputStateCreateInfo mvVertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        mvVertexInput.vertexBindingDescriptionCount = 1;
        mvVertexInput.pVertexBindingDescriptions = &mvVertBinding;
        mvVertexInput.vertexAttributeDescriptionCount = 3;
        mvVertexInput.pVertexAttributeDescriptions = mvVertAttrs;

        VkPipelineInputAssemblyStateCreateInfo mvInputAsm{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        mvInputAsm.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo mvViewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        mvViewportState.viewportCount = 1;
        mvViewportState.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo mvRasterizer{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        mvRasterizer.polygonMode = VK_POLYGON_MODE_FILL;
        mvRasterizer.lineWidth = 1.0f;
        mvRasterizer.cullMode = VK_CULL_MODE_NONE;
        VkPipelineMultisampleStateCreateInfo mvMultisampling{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        mvMultisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT; // No MSAA for MV pass
        VkPipelineDepthStencilStateCreateInfo mvDepthStencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        mvDepthStencil.depthTestEnable = VK_TRUE;
        mvDepthStencil.depthWriteEnable = VK_TRUE;
        mvDepthStencil.depthCompareOp = VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState mvColorBlend{};
        mvColorBlend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo mvBlending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        mvBlending.attachmentCount = 1;
        mvBlending.pAttachments = &mvColorBlend;
        VkDynamicState mvDynStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo mvDynState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        mvDynState.dynamicStateCount = 2;
        mvDynState.pDynamicStates = mvDynStates;

        VkGraphicsPipelineCreateInfo mvGpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        mvGpci.stageCount = 2;
        mvGpci.pStages = mvStages;
        mvGpci.pVertexInputState = &mvVertexInput;
        mvGpci.pInputAssemblyState = &mvInputAsm;
        mvGpci.pViewportState = &mvViewportState;
        mvGpci.pRasterizationState = &mvRasterizer;
        mvGpci.pMultisampleState = &mvMultisampling;
        mvGpci.pDepthStencilState = &mvDepthStencil;
        mvGpci.pColorBlendState = &mvBlending;
        mvGpci.pDynamicState = &mvDynState;
        mvGpci.layout = s.mvPipelineLayout;
        mvGpci.renderPass = s.mvRenderPass;
        if (vkCreateGraphicsPipelines(s.vkDevice, nullptr, 1, &mvGpci, nullptr, &s.mvPipeline) != VK_SUCCESS) {
            LOGE("Failed to create MV graphics pipeline");
            return false;
        }
        vkDestroyShaderModule(s.vkDevice, mvVertModule, nullptr);
        vkDestroyShaderModule(s.vkDevice, mvFragModule, nullptr);
        LOGI("MV graphics pipeline created");

        // MV uniform buffer (previous VP matrices: 2x mat4)
        VkBufferCreateInfo mvUbci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        mvUbci.size = 2 * sizeof(Mat4);
        mvUbci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        vkCreateBuffer(s.vkDevice, &mvUbci, nullptr, &s.mvUniformBuffer);
        VkMemoryRequirements mvUbReq;
        vkGetBufferMemoryRequirements(s.vkDevice, s.mvUniformBuffer, &mvUbReq);
        VkMemoryAllocateInfo mvUbai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mvUbai.allocationSize = mvUbReq.size;
        mvUbai.memoryTypeIndex = findMemoryType(s.vkPhysicalDevice, mvUbReq.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        vkAllocateMemory(s.vkDevice, &mvUbai, nullptr, &s.mvUniformMemory);
        vkBindBufferMemory(s.vkDevice, s.mvUniformBuffer, s.mvUniformMemory, 0);
        vkMapMemory(s.vkDevice, s.mvUniformMemory, 0, 2 * sizeof(Mat4), 0, &s.mvUniformMapped);

        // MV descriptor pool + set
        VkDescriptorPoolSize mvPoolSizes[1] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}};
        VkDescriptorPoolCreateInfo mvDpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        mvDpci.maxSets = 1;
        mvDpci.poolSizeCount = 1;
        mvDpci.pPoolSizes = mvPoolSizes;
        vkCreateDescriptorPool(s.vkDevice, &mvDpci, nullptr, &s.mvDescriptorPool);

        VkDescriptorSetAllocateInfo mvDsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        mvDsai.descriptorPool = s.mvDescriptorPool;
        mvDsai.descriptorSetCount = 1;
        mvDsai.pSetLayouts = &s.mvDescriptorSetLayout;
        vkAllocateDescriptorSets(s.vkDevice, &mvDsai, &s.mvDescriptorSet);

        // Bind both UBOs: binding 0 = current VP (reuse main uniform buffer), binding 1 = prev VP
        VkDescriptorBufferInfo mvDbi0{s.uniformBuffer, 0, 2 * sizeof(Mat4)};
        VkDescriptorBufferInfo mvDbi1{s.mvUniformBuffer, 0, 2 * sizeof(Mat4)};
        VkWriteDescriptorSet mvWds[2] = {};
        mvWds[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        mvWds[0].dstSet = s.mvDescriptorSet;
        mvWds[0].dstBinding = 0;
        mvWds[0].descriptorCount = 1;
        mvWds[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        mvWds[0].pBufferInfo = &mvDbi0;
        mvWds[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        mvWds[1].dstSet = s.mvDescriptorSet;
        mvWds[1].dstBinding = 1;
        mvWds[1].descriptorCount = 1;
        mvWds[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        mvWds[1].pBufferInfo = &mvDbi1;
        vkUpdateDescriptorSets(s.vkDevice, 2, mvWds, 0, nullptr);

        // Initialize previous world matrices vector
        s.prevWorldMatrices.resize(s.models.size(), mat4Identity());
        LOGI("SpaceWarp MV resources ready (MV %ux%u, %zu models)", s.mvWidth, s.mvHeight, s.models.size());
    }
#endif

    // ---- Command pool + buffer + fence ----
    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = s.queueFamilyIndex;
    vkCreateCommandPool(s.vkDevice, &cpci, nullptr, &s.commandPool);

    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = s.commandPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    vkAllocateCommandBuffers(s.vkDevice, &cbai, &s.commandBuffer);

    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    vkCreateFence(s.vkDevice, &fci, nullptr, &s.fence);

    LOGI("Vulkan rendering resources ready");
    return true;
}

// ============================================================================
// Frame rendering
// ============================================================================

static void renderFrame(AppState& s) {
    XrFrameWaitInfo fwi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (xrWaitFrame(s.session, &fwi, &fs) != XR_SUCCESS) return;

    XrFrameBeginInfo fbi{XR_TYPE_FRAME_BEGIN_INFO};
    if (xrBeginFrame(s.session, &fbi) != XR_SUCCESS) return;

    std::vector<XrCompositionLayerBaseHeader*> layers;
    XrCompositionLayerProjection projLayer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};

    if (fs.shouldRender) {
        // Locate views
        XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
        vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        vli.displayTime = fs.predictedDisplayTime;
        vli.space = s.space;
        XrViewState vs{XR_TYPE_VIEW_STATE};
        uint32_t viewCount = 0;
        xrLocateViews(s.session, &vli, &vs, s.eyeCount, &viewCount, s.views.data());

        // On first valid pose, anchor the scene 2m in front of the HMD
        if (!s.sceneAnchored) {
            const XrPosef& pose = s.views[0].pose;
            // Extract HMD forward direction from orientation
            float qx = pose.orientation.x, qy = pose.orientation.y;
            float qz = pose.orientation.z, qw = pose.orientation.w;
            // Forward is -Z in OpenXR
            float fwdX = 2.0f * (qx*qz + qw*qy);
            float fwdZ = 1.0f - 2.0f * (qx*qx + qy*qy);
            // Place scene origin at HMD position + 2m forward, at floor level
            float sceneX = pose.position.x;
            float sceneZ = pose.position.z;
            s.sceneOffset = mat4Translate(sceneX, 0.0f, sceneZ);
            s.sceneAnchored = true;
            LOGI("Scene anchored at HMD position (%.1f, 0, %.1f)", sceneX, sceneZ);
        }

        // Update uniform buffer with view-projection matrices
        Mat4 vpMatrices[2];
        for (uint32_t eye = 0; eye < s.eyeCount; eye++) {
            Mat4 view = mat4View(s.views[eye].pose);
            Mat4 proj = mat4Projection(s.views[eye].fov, 0.01f, 100.0f);
            vpMatrices[eye] = mat4Multiply(proj, view);
        }
        memcpy(s.uniformMapped, vpMatrices, sizeof(vpMatrices));

        // Animate helix spheres
        {
            float t = static_cast<float>(static_cast<double>(fs.predictedDisplayTime) * 1e-9);
            float helixRadius = 3.0f;     // helix radius in meters
            float helixHeight = 3.0f;     // total helix height
            float helixSpeed = 0.5f;      // rotations per second
            float helixCenterZ = -4.0f;   // center of helix in front of HMD

            for (uint32_t i = 0; i < s.HELIX_COUNT; i++) {
                float phase = static_cast<float>(i) / s.HELIX_COUNT * 2.0f * 3.14159f * 2.0f; // 2 full turns
                float angle = phase + t * helixSpeed * 2.0f * 3.14159f;
                float yOffset = (static_cast<float>(i) / s.HELIX_COUNT - 0.5f) * helixHeight;
                // Bobbing motion per sphere
                float bob = 0.3f * sinf(t * 2.0f + phase);

                float x = helixRadius * cosf(angle);
                float y = yOffset + bob + 1.5f; // 1.5m above floor
                float z = helixCenterZ + helixRadius * sinf(angle);

                s.models[s.helixStartIndex + i].worldMatrix = mat4Translate(x, y, z);
            }
        }

        // Acquire color + depth swapchain images
        uint32_t imageIndex = 0;
        XrSwapchainImageAcquireInfo siai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        xrAcquireSwapchainImage(s.swapchain, &siai, &imageIndex);
        XrSwapchainImageWaitInfo siwi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        siwi.timeout = XR_INFINITE_DURATION;
        xrWaitSwapchainImage(s.swapchain, &siwi);

        uint32_t depthImageIndex = 0;
        xrAcquireSwapchainImage(s.depthSwapchain, &siai, &depthImageIndex);
        xrWaitSwapchainImage(s.depthSwapchain, &siwi);

#if USE_SPACEWARP
        // Acquire MV swapchain images
        uint32_t mvImageIndex = 0;
        xrAcquireSwapchainImage(s.mvSwapchain, &siai, &mvImageIndex);
        xrWaitSwapchainImage(s.mvSwapchain, &siwi);
        uint32_t mvDepthImageIndex = 0;
        xrAcquireSwapchainImage(s.mvDepthSwapchain, &siai, &mvDepthImageIndex);
        xrWaitSwapchainImage(s.mvDepthSwapchain, &siwi);

        // Update MV prev VP uniform buffer
        memcpy(s.mvUniformMapped, s.prevVpMatrices, sizeof(s.prevVpMatrices));
#endif

        // Record command buffer
        vkWaitForFences(s.vkDevice, 1, &s.fence, VK_TRUE, UINT64_MAX);
        vkResetFences(s.vkDevice, 1, &s.fence);
        vkResetCommandBuffer(s.commandBuffer, 0);

        VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(s.commandBuffer, &cbbi);

        VkClearValue clearValues[2] = {};
        clearValues[0].color = {{0.02f, 0.02f, 0.05f, 1.0f}};
        clearValues[1].depthStencil = {1.0f, 0};

        VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rpbi.renderPass = s.renderPass;
        rpbi.framebuffer = s.framebuffers[imageIndex];
        rpbi.renderArea = {{0, 0}, {s.swapchainWidth, s.swapchainHeight}};
        rpbi.clearValueCount = 2;
        rpbi.pClearValues = clearValues;
        vkCmdBeginRenderPass(s.commandBuffer, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport viewport{0, 0, (float)s.swapchainWidth, (float)s.swapchainHeight, 0, 1};
        VkRect2D scissor{{0, 0}, {s.swapchainWidth, s.swapchainHeight}};
        vkCmdSetViewport(s.commandBuffer, 0, 1, &viewport);
        vkCmdSetScissor(s.commandBuffer, 0, 1, &scissor);

        vkCmdBindPipeline(s.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, s.pipeline);
        vkCmdBindDescriptorSets(s.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                s.pipelineLayout, 0, 1, &s.descriptorSet, 0, nullptr);

        VkDeviceSize vbOffset = 0;
        vkCmdBindVertexBuffers(s.commandBuffer, 0, 1, &s.vertexBuffer, &vbOffset);

        // Draw each model with its world matrix via push constants
        for (const auto& model : s.models) {
            Mat4 worldMat = mat4Multiply(s.sceneOffset, model.worldMatrix);
            vkCmdPushConstants(s.commandBuffer, s.pipelineLayout,
                               VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(Mat4), &worldMat);
            vkCmdDraw(s.commandBuffer, model.vertexCount, 1, model.firstVertex, 0);
        }

        vkCmdEndRenderPass(s.commandBuffer);

#if USE_SPACEWARP
        // ---- Motion vector render pass (same command buffer) ----
        if (!s.swFirstFrame) {
            VkClearValue mvClearValues[2] = {};
            mvClearValues[0].color = {{0.0f, 0.0f, 0.0f, 0.0f}}; // zero motion
            mvClearValues[1].depthStencil = {1.0f, 0};

            VkRenderPassBeginInfo mvRpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            mvRpbi.renderPass = s.mvRenderPass;
            mvRpbi.framebuffer = s.mvFramebuffers[mvImageIndex];
            mvRpbi.renderArea = {{0, 0}, {s.mvWidth, s.mvHeight}};
            mvRpbi.clearValueCount = 2;
            mvRpbi.pClearValues = mvClearValues;
            vkCmdBeginRenderPass(s.commandBuffer, &mvRpbi, VK_SUBPASS_CONTENTS_INLINE);

            VkViewport mvViewport{0, 0, (float)s.mvWidth, (float)s.mvHeight, 0, 1};
            VkRect2D mvScissor{{0, 0}, {s.mvWidth, s.mvHeight}};
            vkCmdSetViewport(s.commandBuffer, 0, 1, &mvViewport);
            vkCmdSetScissor(s.commandBuffer, 0, 1, &mvScissor);

            vkCmdBindPipeline(s.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, s.mvPipeline);
            vkCmdBindDescriptorSets(s.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    s.mvPipelineLayout, 0, 1, &s.mvDescriptorSet, 0, nullptr);

            VkDeviceSize mvVbOffset = 0;
            vkCmdBindVertexBuffers(s.commandBuffer, 0, 1, &s.vertexBuffer, &mvVbOffset);

            // Draw each model with current + previous world matrices
            for (size_t i = 0; i < s.models.size(); i++) {
                Mat4 pushData[2];
                pushData[0] = mat4Multiply(s.sceneOffset, s.models[i].worldMatrix); // current
                pushData[1] = s.prevWorldMatrices[i]; // previous (already includes sceneOffset)
                vkCmdPushConstants(s.commandBuffer, s.mvPipelineLayout,
                                   VK_SHADER_STAGE_VERTEX_BIT, 0, 2 * sizeof(Mat4), pushData);
                vkCmdDraw(s.commandBuffer, s.models[i].vertexCount, 1, s.models[i].firstVertex, 0);
            }

            vkCmdEndRenderPass(s.commandBuffer);
        }
#endif

        vkEndCommandBuffer(s.commandBuffer);

        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &s.commandBuffer;
        vkQueueSubmit(s.vkQueue, 1, &si, s.fence);

        // Wait for GPU before releasing swapchain
        vkWaitForFences(s.vkDevice, 1, &s.fence, VK_TRUE, UINT64_MAX);

        XrSwapchainImageReleaseInfo siri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xrReleaseSwapchainImage(s.swapchain, &siri);
        xrReleaseSwapchainImage(s.depthSwapchain, &siri);
#if USE_SPACEWARP
        xrReleaseSwapchainImage(s.mvSwapchain, &siri);
        xrReleaseSwapchainImage(s.mvDepthSwapchain, &siri);
#endif

        // Store previous frame matrices for next frame's MV pass
#if USE_SPACEWARP
        memcpy(s.prevVpMatrices, vpMatrices, sizeof(vpMatrices));
        for (size_t i = 0; i < s.models.size(); i++) {
            s.prevWorldMatrices[i] = mat4Multiply(s.sceneOffset, s.models[i].worldMatrix);
        }
        s.swFirstFrame = false;
#endif

        // Set up composition layer with depth submission
#if USE_SPACEWARP
        XrCompositionLayerSpaceWarpInfoFB spaceWarpInfos[2] = {};
#endif
        for (uint32_t eye = 0; eye < s.eyeCount; eye++) {
            // Depth info — chained into projection view
            s.depthInfos[eye].type = XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR;
            s.depthInfos[eye].next = nullptr;
            s.depthInfos[eye].subImage.swapchain = s.depthSwapchain;
            s.depthInfos[eye].subImage.imageArrayIndex = eye;
            s.depthInfos[eye].subImage.imageRect = {{0, 0},
                {(int32_t)s.swapchainWidth, (int32_t)s.swapchainHeight}};
            s.depthInfos[eye].minDepth = 0.0f;
            s.depthInfos[eye].maxDepth = 1.0f;
            s.depthInfos[eye].nearZ = 0.01f;
            s.depthInfos[eye].farZ = 100.0f;

#if USE_SPACEWARP
            // Chain SpaceWarpInfoFB after depth info (only after first frame)
            if (!s.swFirstFrame) {
                spaceWarpInfos[eye].type = XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB;
                spaceWarpInfos[eye].next = nullptr;
                spaceWarpInfos[eye].layerFlags = 0;
                spaceWarpInfos[eye].motionVectorSubImage.swapchain = s.mvSwapchain;
                spaceWarpInfos[eye].motionVectorSubImage.imageArrayIndex = eye;
                spaceWarpInfos[eye].motionVectorSubImage.imageRect = {{0, 0},
                    {(int32_t)s.mvWidth, (int32_t)s.mvHeight}};
                spaceWarpInfos[eye].appSpaceDeltaPose = {{0, 0, 0, 1}, {0, 0, 0}}; // identity
                spaceWarpInfos[eye].depthSubImage.swapchain = s.mvDepthSwapchain;
                spaceWarpInfos[eye].depthSubImage.imageArrayIndex = eye;
                spaceWarpInfos[eye].depthSubImage.imageRect = {{0, 0},
                    {(int32_t)s.mvWidth, (int32_t)s.mvHeight}};
                spaceWarpInfos[eye].minDepth = 0.0f;
                spaceWarpInfos[eye].maxDepth = 1.0f;
                spaceWarpInfos[eye].nearZ = 0.01f;
                spaceWarpInfos[eye].farZ = 100.0f;
                s.depthInfos[eye].next = &spaceWarpInfos[eye];
            }
#endif

            s.projViews[eye].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            s.projViews[eye].next = &s.depthInfos[eye]; // Chain depth info (+ spacewarp if enabled)
            s.projViews[eye].pose = s.views[eye].pose;
            s.projViews[eye].fov = s.views[eye].fov;
            s.projViews[eye].subImage.swapchain = s.swapchain;
            s.projViews[eye].subImage.imageArrayIndex = eye;
            s.projViews[eye].subImage.imageRect = {{0, 0},
                {(int32_t)s.swapchainWidth, (int32_t)s.swapchainHeight}};
        }
        projLayer.space = s.space;
        projLayer.viewCount = s.eyeCount;
        projLayer.views = s.projViews.data();
        layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&projLayer));
    }

    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
    fei.displayTime = fs.predictedDisplayTime;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    fei.layerCount = static_cast<uint32_t>(layers.size());
    fei.layers = layers.data();
    xrEndFrame(s.session, &fei);
}

// ============================================================================
// Session lifecycle
// ============================================================================

static void handleSessionStateChange(AppState& s, XrSessionState state) {
    s.sessionState = state;
    LOGI("Session state: %d", state);

    if (state == XR_SESSION_STATE_READY) {
        XrSessionBeginInfo sbi{XR_TYPE_SESSION_BEGIN_INFO};
        sbi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        if (xrBeginSession(s.session, &sbi) == XR_SUCCESS) {
            s.sessionRunning = true;
            LOGI("Session started");

            // Request 120Hz refresh rate
            PFN_xrRequestDisplayRefreshRateFB xrRequestDisplayRefreshRateFB = nullptr;
            xrGetInstanceProcAddr(s.instance, "xrRequestDisplayRefreshRateFB",
                                  reinterpret_cast<PFN_xrVoidFunction*>(&xrRequestDisplayRefreshRateFB));
            if (xrRequestDisplayRefreshRateFB) {
                XrResult rrResult = xrRequestDisplayRefreshRateFB(s.session, 120.0f);
                LOGI("Requested 120Hz: %s", rrResult == XR_SUCCESS ? "OK" : "FAILED");
            }
        }
    } else if (state == XR_SESSION_STATE_STOPPING) {
        s.sessionRunning = false;
        xrEndSession(s.session);
        LOGI("Session stopped");
    } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
        s.exitRequested = true;
    }
}

static void pollEvents(AppState& s) {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(s.instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            auto* sce = reinterpret_cast<XrEventDataSessionStateChanged*>(&ev);
            handleSessionStateChange(s, sce->state);
        }
        ev.type = XR_TYPE_EVENT_DATA_BUFFER;
    }
}

// ============================================================================
// Android app lifecycle
// ============================================================================

static void handleAppCmd(struct android_app* app, int32_t cmd) {
    AppState* s = static_cast<AppState*>(app->userData);
    switch (cmd) {
    case APP_CMD_RESUME:
        s->resumed = true;
        LOGI("App resumed");
        break;
    case APP_CMD_PAUSE:
        s->resumed = false;
        LOGI("App paused");
        break;
    case APP_CMD_DESTROY:
        s->exitRequested = true;
        LOGI("App destroyed");
        break;
    }
}

void android_main(struct android_app* app) {
    AppState state;
    state.app = app;
    app->userData = &state;
    app->onAppCmd = handleAppCmd;

    LOGI("=== Vulkan Multiview MSAA Test ===");

    if (!initOpenXR(state)) {
        LOGE("OpenXR init failed");
        return;
    }

    if (!initVulkanRendering(state)) {
        LOGE("Vulkan rendering init failed");
        return;
    }

    LOGI("Entering main loop");
    while (!state.exitRequested) {
        // Process Android events
        int events;
        struct android_poll_source* source;
        while (ALooper_pollAll(0, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
            if (source) source->process(app, source);
        }

        pollEvents(state);

        if (state.sessionRunning) {
            renderFrame(state);
        }
    }

    LOGI("Shutting down");
    vkDeviceWaitIdle(state.vkDevice);

    // Cleanup would go here in production
}

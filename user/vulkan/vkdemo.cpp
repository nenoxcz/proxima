// vkdemo.cpp - Vulkan on Proxima OS through SwiftShader, linked in statically.
// 1. compute: squares 1M floats on the GPU device (SwiftShader runs it on the
//    CPU cores, JIT-compiled by Subzero) and checks every result
// 2. graphics: draws a colored triangle into a 256x256 image, checks a few
//    pixels, times frames and saves the picture as TRI.PPM
// 3. ids: a 3D dispatch with a base group checks the ids every invocation
//    sees, once without and once with a barrier and shared memory
// The shader headers (*.comp.h, *.frag.h, *.vert.h) are SPIR-V made from the
// shader sources next to them with:
//   glslangValidator -V --vn spv_tri_vert -o tri.vert.h tri.vert
#include <vulkan/vulkan.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "ids.comp.h"
#include "idsb.comp.h"
#include "square.comp.h"
#include "tri.frag.h"
#include "tri.vert.h"

#define CHECK(x)                                                              \
    do {                                                                      \
        VkResult r_ = (x);                                                    \
        if (r_ != VK_SUCCESS) {                                               \
            printf("VKDEMO fail %s = %d (line %d)\n", #x, (int)r_, __LINE__); \
            exit(1);                                                          \
        }                                                                     \
    } while (0)

static uint64_t now_ns() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec;
}

static VkDevice dev;
static VkPhysicalDevice phys;
static VkQueue queue;
static uint32_t qfam;
static VkCommandPool pool;

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    printf("VKDEMO fail no memory type\n");
    exit(1);
}

struct Buffer {
    VkBuffer buf;
    VkDeviceMemory mem;
    void* map;
};

static Buffer make_buffer(VkDeviceSize size, VkBufferUsageFlags usage) {
    Buffer b{};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    CHECK(vkCreateBuffer(dev, &bi, nullptr, &b.buf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, b.buf, &mr);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkAllocateMemory(dev, &ai, nullptr, &b.mem));
    CHECK(vkBindBufferMemory(dev, b.buf, b.mem, 0));
    CHECK(vkMapMemory(dev, b.mem, 0, size, 0, &b.map));
    return b;
}

static VkShaderModule make_shader(const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    si.codeSize = bytes;
    si.pCode = code;
    VkShaderModule m;
    CHECK(vkCreateShaderModule(dev, &si, nullptr, &m));
    return m;
}

static VkCommandBuffer begin_cmd() {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb;
    CHECK(vkAllocateCommandBuffers(dev, &ai, &cb));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(cb, &bi));
    return cb;
}

static void submit_wait(VkCommandBuffer cb) {
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence f;
    CHECK(vkCreateFence(dev, &fi, nullptr, &f));
    CHECK(vkQueueSubmit(queue, 1, &si, f));
    CHECK(vkWaitForFences(dev, 1, &f, VK_TRUE, UINT64_MAX));
    vkDestroyFence(dev, f, nullptr);
}

static int compute_test() {
    const uint32_t N = 1 << 20;
    Buffer b = make_buffer(N * sizeof(float), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    float* v = (float*)b.map;
    for (uint32_t i = 0; i < N; i++) v[i] = (float)(i % 1000) * 0.5f;

    VkDescriptorSetLayoutBinding lb{};
    lb.binding = 0;
    lb.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    lb.descriptorCount = 1;
    lb.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1;
    li.pBindings = &lb;
    VkDescriptorSetLayout dsl;
    CHECK(vkCreateDescriptorSetLayout(dev, &li, nullptr, &dsl));
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &dsl;
    VkPipelineLayout pl;
    CHECK(vkCreatePipelineLayout(dev, &pli, nullptr, &pl));

    uint64_t t0 = now_ns();
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = make_shader(spv_square_comp, sizeof(spv_square_comp));
    ci.stage.pName = "main";
    ci.layout = pl;
    VkPipeline pipe;
    CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe));
    uint64_t t1 = now_ns();

    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 1;
    dpi.poolSizeCount = 1;
    dpi.pPoolSizes = &ps;
    VkDescriptorPool dp;
    CHECK(vkCreateDescriptorPool(dev, &dpi, nullptr, &dp));
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = dp;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &dsl;
    VkDescriptorSet ds;
    CHECK(vkAllocateDescriptorSets(dev, &dai, &ds));
    VkDescriptorBufferInfo dbi{b.buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = ds;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w.pBufferInfo = &dbi;
    vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);

    VkCommandBuffer cb = begin_cmd();
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
    vkCmdDispatch(cb, N / 64, 1, 1);
    CHECK(vkEndCommandBuffer(cb));
    uint64_t t2 = now_ns();
    submit_wait(cb);
    uint64_t t3 = now_ns();
    // Twice more on the results, to see the cost without first-use work
    // (the values only grow; the check below uses the first run's copy)
    float* keep = (float*)malloc(N * sizeof(float));
    memcpy(keep, v, N * sizeof(float));
    uint64_t again = UINT64_MAX;
#ifdef VKDEMO_PROFILE
    for (int k = 0; k < 4000; k++) {
#else
    for (int k = 0; k < 10; k++) {
#endif
        uint64_t a = now_ns();
        submit_wait(cb);
        uint64_t d = now_ns() - a;
        if (d < again) again = d;
#ifdef VKDEMO_PROFILE
        if (k < 12) printf("VKDEMO run %d: %llu us\n", k, (unsigned long long)(d / 1000));
        static uint64_t acc; acc += d;
        if (k % 100 == 99) { printf("VKDEMO runs %d-%d: %llu us each\n", k - 99, k, (unsigned long long)(acc / 100000)); acc = 0; }
#endif
    }
    memcpy(v, keep, N * sizeof(float));
    free(keep);

    int bad = 0;
    for (uint32_t i = 0; i < N; i++) {
        float x = (float)(i % 1000) * 0.5f;
        if (v[i] != x * x + 1.0f) bad++;
    }
    // The same work on one core in plain C++, for scale
    for (uint32_t i = 0; i < N; i++) v[i] = (float)(i % 1000) * 0.5f;
    uint64_t c0 = now_ns();
    for (uint32_t i = 0; i < N; i++) v[i] = v[i] * v[i] + 1.0f;
    uint64_t c1 = now_ns();
    // An empty submit: what one round trip to the device's threads costs
    uint64_t e0 = now_ns();
    for (int k = 0; k < 10; k++) {
        VkCommandBuffer ec = begin_cmd();
        CHECK(vkEndCommandBuffer(ec));
        submit_wait(ec);
        vkFreeCommandBuffers(dev, pool, 1, &ec);
    }
    uint64_t e1 = now_ns();
    printf("VKDEMO same loop in C++ on one core %llu us, empty submit+wait %llu us\n",
           (unsigned long long)((c1 - c0) / 1000), (unsigned long long)((e1 - e0) / 10000));
    printf("VKDEMO compute 1M floats: wrong %d, shader compile %llu us, first run %llu us, then %llu us (%llu MB/s)\n",
           bad, (unsigned long long)((t1 - t0) / 1000), (unsigned long long)((t3 - t2) / 1000),
           (unsigned long long)(again / 1000), (unsigned long long)(2ull * N * 4 * 1000 / (again + 1)));
    return bad;
}

// A 3D dispatch with a base group (vkCmdDispatchBase): every invocation
// writes its ids, and the CPU checks all of them. "barrier" picks the shader
// that swaps values through shared memory across a barrier.
static int ids_test(bool barrier) {
    const uint32_t LX = barrier ? 6 : 8, LY = barrier ? 3 : 4, LZ = 2;  // local size (as in the shaders)
    const uint32_t BX = 1, BY = 2, BZ = 1;               // base group
    const uint32_t GX = 5, GY = 3, GZ = 2;               // group count
    const uint32_t W = GX * LX, H = GY * LY, D = GZ * LZ;
    const uint32_t N = W * H * D;
    Buffer b = make_buffer(N * 2 * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    uint32_t* v = (uint32_t*)b.map;
    memset(v, 0xff, N * 2 * sizeof(uint32_t));

    VkDescriptorSetLayoutBinding lb{};
    lb.binding = 0;
    lb.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    lb.descriptorCount = 1;
    lb.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1;
    li.pBindings = &lb;
    VkDescriptorSetLayout dsl;
    CHECK(vkCreateDescriptorSetLayout(dev, &li, nullptr, &dsl));
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &dsl;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pr;
    VkPipelineLayout pl;
    CHECK(vkCreatePipelineLayout(dev, &pli, nullptr, &pl));

    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = barrier ? make_shader(spv_idsb_comp, sizeof(spv_idsb_comp))
                              : make_shader(spv_ids_comp, sizeof(spv_ids_comp));
    ci.stage.pName = "main";
    ci.layout = pl;
    VkPipeline pipe;
    CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe));

    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 1;
    dpi.poolSizeCount = 1;
    dpi.pPoolSizes = &ps;
    VkDescriptorPool dp;
    CHECK(vkCreateDescriptorPool(dev, &dpi, nullptr, &dp));
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = dp;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &dsl;
    VkDescriptorSet ds;
    CHECK(vkAllocateDescriptorSets(dev, &dai, &ds));
    VkDescriptorBufferInfo dbi{b.buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = ds;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w.pBufferInfo = &dbi;
    vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);

    uint32_t pc[8] = {BX * LX, BY * LY, BZ * LZ, 0, W, H, D, 0};
    VkCommandBuffer cb = begin_cmd();
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
    vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), pc);
    vkCmdDispatchBase(cb, BX, BY, BZ, GX, GY, GZ);
    CHECK(vkEndCommandBuffer(cb));
    submit_wait(cb);

    int bad = 0;
    for (uint32_t z = 0; z < D; z++)
        for (uint32_t y = 0; y < H; y++)
            for (uint32_t x = 0; x < W; x++) {
                uint32_t idx = (z * H + y) * W + x;
                uint32_t gx = BX * LX + x, gy = BY * LY + y, gz = BZ * LZ + z;
                uint32_t wx = gx / LX, wy = gy / LY, wz = gz / LZ;
                uint32_t lx = gx % LX, ly = gy % LY, lz = gz % LZ;
                uint32_t lidx = (lz * LY + ly) * LX + lx;
                uint32_t want0;
                if (barrier) {
                    uint32_t m = LX * LY * LZ - 1 - lidx;  // mirror invocation
                    uint32_t mx = wx * LX + m % LX, my = wy * LY + (m / LX) % LY, mz = wz * LZ + m / (LX * LY);
                    want0 = mx | (my << 10) | (mz << 20);
                } else {
                    want0 = gx | (gy << 10) | (gz << 20);
                }
                uint32_t want1 = lidx | (wx << 8) | (wy << 16) | (wz << 24);
                if (v[2 * idx] != want0 || v[2 * idx + 1] != want1) bad++;
            }
    printf("VKDEMO ids 3D dispatch with base%s: %u invocations, wrong %d\n",
           barrier ? " (barrier, shared memory)" : "", N, bad);
    return bad;
}

static int graphics_test(int frames) {
    const uint32_t W = 256, H = 256;
    const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;

    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = fmt;
    ii.extent = {W, H, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage img;
    CHECK(vkCreateImage(dev, &ii, nullptr, &img));
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, img, &mr);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = mem_type(mr.memoryTypeBits, 0);
    VkDeviceMemory imem;
    CHECK(vkAllocateMemory(dev, &ai, nullptr, &imem));
    CHECK(vkBindImageMemory(dev, img, imem, 0));

    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view;
    CHECK(vkCreateImageView(dev, &vi, nullptr, &view));

    VkAttachmentDescription ad{};
    ad.format = fmt;
    ad.samples = VK_SAMPLE_COUNT_1_BIT;
    ad.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ad.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ad.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    ad.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    ad.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ad.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference ar{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sd{};
    sd.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sd.colorAttachmentCount = 1;
    sd.pColorAttachments = &ar;
    VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpi.attachmentCount = 1;
    rpi.pAttachments = &ad;
    rpi.subpassCount = 1;
    rpi.pSubpasses = &sd;
    VkRenderPass rp;
    CHECK(vkCreateRenderPass(dev, &rpi, nullptr, &rp));

    VkFramebufferCreateInfo fbi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fbi.renderPass = rp;
    fbi.attachmentCount = 1;
    fbi.pAttachments = &view;
    fbi.width = W;
    fbi.height = H;
    fbi.layers = 1;
    VkFramebuffer fb;
    CHECK(vkCreateFramebuffer(dev, &fbi, nullptr, &fb));

    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout pl;
    CHECK(vkCreatePipelineLayout(dev, &pli, nullptr, &pl));

    VkPipelineShaderStageCreateInfo st[2]{};
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    st[0].module = make_shader(spv_tri_vert, sizeof(spv_tri_vert));
    st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[1].module = make_shader(spv_tri_frag, sizeof(spv_tri_frag));
    st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp{0, 0, (float)W, (float)H, 0, 1};
    VkRect2D sc{{0, 0}, {W, H}};
    VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vs.viewportCount = 1;
    vs.pViewports = &vp;
    vs.scissorCount = 1;
    vs.pScissors = &sc;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.stageCount = 2;
    gi.pStages = st;
    gi.pVertexInputState = &vin;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vs;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pColorBlendState = &cb;
    gi.layout = pl;
    gi.renderPass = rp;
    uint64_t t0 = now_ns();
    VkPipeline pipe;
    CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, nullptr, &pipe));
    uint64_t t1 = now_ns();

    Buffer out = make_buffer(W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

    // One frame: clear, draw, copy out. The first also JIT-compiles the
    // shaders' draw routines, so it is timed apart from the rest.
    uint64_t first = 0, rest = 0;
    for (int f = 0; f < frames; f++) {
        uint64_t a = now_ns();
        VkCommandBuffer c = begin_cmd();
        VkClearValue clear{};
        clear.color = {{0.1f, 0.1f, 0.15f, 1.0f}};
        VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rb.renderPass = rp;
        rb.framebuffer = fb;
        rb.renderArea = sc;
        rb.clearValueCount = 1;
        rb.pClearValues = &clear;
        vkCmdBeginRenderPass(c, &rb, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdDraw(c, 3, 1, 0, 0);
        vkCmdEndRenderPass(c);
        VkBufferImageCopy bic{};
        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        bic.imageExtent = {W, H, 1};
        vkCmdCopyImageToBuffer(c, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buf, 1, &bic);
        CHECK(vkEndCommandBuffer(c));
        submit_wait(c);
        vkFreeCommandBuffers(dev, pool, 1, &c);
        uint64_t d = now_ns() - a;
        if (f == 0) first = d; else rest += d;
    }

    const uint8_t* px = (const uint8_t*)out.map;
    auto at = [&](uint32_t x, uint32_t y) { return px + (y * W + x) * 4; };
    const uint8_t* c = at(W / 2, H / 2);       // inside: a mix of all three
    const uint8_t* corner = at(2, 2);          // outside: the clear color
    const uint8_t* top = at(W / 2, H * 12 / 100);  // near the red corner
    int bad = 0;
    if (corner[0] != 26 || corner[1] != 26 || corner[2] != 38) bad++;
    if (!(c[0] > 40 && c[1] > 40 && c[2] > 40)) bad++;
    if (!(top[0] > 200 && top[1] < 60 && top[2] < 60)) bad++;
    uint64_t sum = 0;
    int lit = 0;
    for (uint32_t i = 0; i < W * H; i++) {
        sum = sum * 31 + px[i * 4] + px[i * 4 + 1] * 7 + px[i * 4 + 2] * 13;
        if (px[i * 4] != 26 || px[i * 4 + 1] != 26) lit++;
    }
    printf("VKDEMO triangle %ux%u: wrong %d, pixels lit %d, center %u,%u,%u, top %u,%u,%u, hash %llx\n",
           W, H, bad, lit, c[0], c[1], c[2], top[0], top[1], top[2], (unsigned long long)sum);
    printf("VKDEMO pipeline compile %llu us, first frame %llu us, then %llu us a frame (%d frames)\n",
           (unsigned long long)((t1 - t0) / 1000), (unsigned long long)(first / 1000),
           (unsigned long long)(frames > 1 ? rest / (frames - 1) / 1000 : 0), frames);

    FILE* f = fopen("TRI.PPM", "wb");
    if (f) {
        fprintf(f, "P6\n%u %u\n255\n", W, H);
        for (uint32_t i = 0; i < W * H; i++) fwrite(px + i * 4, 1, 3, f);
        fclose(f);
        printf("VKDEMO saved TRI.PPM\n");
    }
    return bad;
}

int main() {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "vkdemo";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst;
    uint64_t t0 = now_ns();
    CHECK(vkCreateInstance(&ici, nullptr, &inst));

    uint32_t n = 1;
    CHECK(vkEnumeratePhysicalDevices(inst, &n, &phys));
    VkPhysicalDeviceProperties pp;
    vkGetPhysicalDeviceProperties(phys, &pp);
    printf("VKDEMO device: %s, Vulkan %u.%u.%u\n", pp.deviceName, VK_VERSION_MAJOR(pp.apiVersion),
           VK_VERSION_MINOR(pp.apiVersion), VK_VERSION_PATCH(pp.apiVersion));

    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, nullptr);
    VkQueueFamilyProperties qp[8];
    if (nq > 8) nq = 8;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qp);
    qfam = 0;
    for (uint32_t i = 0; i < nq; i++)
        if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; break; }
    float prio = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = qfam;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    CHECK(vkCreateDevice(phys, &di, nullptr, &dev));
    vkGetDeviceQueue(dev, qfam, 0, &queue);
    VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = qfam;
    CHECK(vkCreateCommandPool(dev, &cpi, nullptr, &pool));
    printf("VKDEMO device ready in %llu us\n", (unsigned long long)((now_ns() - t0) / 1000));

    int bad = compute_test();
    bad += ids_test(false);
    bad += ids_test(true);
    bad += graphics_test(20);
    vkDeviceWaitIdle(dev);
    printf("VKDEMO done, failures %d\n", bad);
    return bad ? 1 : 0;
}

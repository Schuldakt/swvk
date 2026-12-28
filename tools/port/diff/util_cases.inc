// Shared by both sides: computes function `fn` on inputs `in`, writes results to `out`.
// The including file defines NS (namespace of the functions) and FMTINFO (lookup function).
static void run_case(int fn, const uint32_t* in, uint32_t* out) {
  auto f32 = [&](int i) { float f; std::memcpy(&f, &in[i], 4); return f; };
  VkExtent3D e0{in[0], in[1], in[2]}, e1{in[3], in[4], in[5]}, e2{in[6], in[7], in[8]}, e3{in[9], in[10], in[11]};
  VkOffset3D o0{int32_t(in[0]), int32_t(in[1]), int32_t(in[2])};
  VkComponentMapping m0{VkComponentSwizzle(in[0] % 7), VkComponentSwizzle(in[1] % 7), VkComponentSwizzle(in[2] % 7), VkComponentSwizzle(in[3] % 7)};
  VkComponentMapping m1{VkComponentSwizzle(in[4] % 7), VkComponentSwizzle(in[5] % 7), VkComponentSwizzle(in[6] % 7), VkComponentSwizzle(in[7] % 7)};
  auto putE = [&](VkExtent3D e) { out[0] = e.width; out[1] = e.height; out[2] = e.depth; };
  auto putO = [&](VkOffset3D o) { out[0] = uint32_t(o.x); out[1] = uint32_t(o.y); out[2] = uint32_t(o.z); };
  auto putM = [&](VkComponentMapping m) { out[0] = m.r; out[1] = m.g; out[2] = m.b; out[3] = m.a; };
  switch (fn) {
    case 0: out[0] = NS::computeMipLevelCount(e0); break;
    case 1: out[0] = NS::pipelineStages(in[0]); out[1] = NS::shaderStages(in[1]); break;
    case 2: out[0] = NS::isBlockAligned(o0, e1); break;                 // block size nonzero
    case 3: out[0] = NS::isBlockAligned(o0, e1, e2, e3); break;
    case 4: putE(NS::computeMipLevelExtent(e0, in[3] % 32)); break;
    case 5: putO(NS::computeMipLevelOffset(o0, in[3] % 32)); break;
    case 6: putO(NS::computeBlockOffset(o0, e1)); break;
    case 7: putE(NS::computeBlockCount(e0, e1)); break;
    case 8: putE(NS::computeMaxBlockCount(o0, e1, e2)); break;
    case 9: putE(NS::snapExtent3D(o0, e1, e2)); break;
    case 10: putE(NS::computeBlockExtent(e0, e1)); out[3] = NS::flattenImageExtent(e0); break;
    case 11: out[0] = NS::remapComponentMask(in[8] & 15, m0); break;
    case 12: putM(NS::invertComponentMapping(m0)); break;
    case 13: putM(NS::resolveSrcComponentMapping(m0, m1)); break;
    case 14: out[0] = NS::remapAlphaToColorBlendFactor(VkBlendFactor(in[0] % 19)); out[1] = NS::isBlendConstantBlendFactor(VkBlendFactor(in[0] % 19)); out[2] = NS::isDualSourceBlendFactor(VkBlendFactor(in[0] % 19)); break;
    case 15: out[0] = NS::isIdentityMapping(m0); out[1] = NS::getComponentIndex(VkComponentSwizzle(in[4] % 7), in[5]); break;
    case 16: { VkClearColorValue c; std::memcpy(&c, &in[8], 16); VkClearColorValue r = NS::swizzleClearColor(c, m0); std::memcpy(out, &r, 16); } break;
    case 17: out[0] = NS::computeUnorm(f32(0), 1 + in[1] % 16); out[1] = NS::computeSnorm(f32(0), 2 + in[1] % 15); break;
    case 18: { static const VkFormat fmts[] = {VK_FORMAT_BC1_RGB_SRGB_BLOCK, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK, VK_FORMAT_BC4_SNORM_BLOCK, VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_BC5_SNORM_BLOCK, VK_FORMAT_BC5_UNORM_BLOCK, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_BC7_UNORM_BLOCK};
               VkClearColorValue c; std::memcpy(&c, &in[8], 16); VkClearColorValue r = NS::encodeClearBlockValue(fmts[in[0] % 10], c); std::memcpy(out, &r, 16); } break;
    case 19: { static const VkFormat fmts[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_R8_UNORM, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT};
               VkFormat f = fmts[in[3] % 7]; VkExtent3D e{1 + in[0] % 64, 1 + in[1] % 64, 1 + in[2] % 8};
               VkDeviceSize a = NS::computeImageDataSize(f, e); out[0] = uint32_t(a);
               VkImageAspectFlags asp = f == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM ? (in[4] % 2 ? VK_IMAGE_ASPECT_PLANE_0_BIT : VK_IMAGE_ASPECT_PLANE_1_BIT) : FMTINFO(f)->aspectMask;
               out[1] = uint32_t(NS::computeImageDataSize(f, e, asp));
               putE(NS::computeMipLevelExtent(e, in[5] % 8, f, asp)); out[3] = out[2]; out[2] = out[1]; } break;
    case 20: { static const VkSampleCountFlagBits counts[] = {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_2_BIT, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_8_BIT, VK_SAMPLE_COUNT_16_BIT};
               VkSampleLocationsInfoEXT l = NS::setupSampleLocations(counts[in[0] % 5], in[1] % 2);
               out[0] = l.sType; out[1] = l.sampleLocationsPerPixel; out[2] = l.sampleLocationGridSize.width * 16 + l.sampleLocationGridSize.height; out[3] = l.sampleLocationsCount;
               float sx = 0, sy = 0; for (uint32_t i = 0; i < l.sampleLocationsCount; i++) { sx += l.pSampleLocations[i].x * float(i + 1); sy += l.pSampleLocations[i].y * float(i + 3); }
               std::memcpy(&out[4], &sx, 4); std::memcpy(&out[5], &sy, 4); } break;
  }
}

// Runs one case with either half.
template <typename Blitter, typename HudPtr, typename SetGamma, typename SetCursor, typename Present, typename MakeHud, typename MakeBlitter>
void runFrames(const Case& c, Result& r, MakeHud makeHud, MakeBlitter makeBlitter, SetGamma setGamma, SetCursor setCursor, Present present) {
  g = { }; g.c = &c; g.r = &r; g.skipText = c.changedText; static const Frame none = { }; g.f = &none; fakeTime(1'000'000'000);
  SetEnvironmentVariableA(HUD_VARIABLE, c.env.empty() ? nullptr : c.env.c_str());
  { HudPtr hud = makeHud(); Blitter blitter = makeBlitter(); Presenter presenter; Rc<N(Image)> images[2]; Rc<N(CommandList)> cmd(new N(CommandList)());
    for (auto& f : c.frames) { g.f = &f; fakeTime(f.ticks);
      if (f.gamma) setGamma(blitter, f); if (f.cursor) setCursor(blitter, f);
      if (f.setPos) blitter->setCursorPos({ { f.pos.x, f.pos.y }, { f.pos.w, f.pos.h } });
      if (f.hud) hud->update(presenter);
      for (int i = 0; i < 2; i++) { auto& v = i ? f.dst : f.src; if (f.sameImage && images[i] != nullptr) continue; N(ImageCreateInfo) info = { }; info.type = VK_IMAGE_TYPE_2D; info.format = VkFormat(v.format); info.sampleCount = VkSampleCountFlagBits(v.samples); info.extent = { v.width, v.height, 1u }; info.numLayers = info.mipLevels = 1u; info.layout = i ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; info.colorSpace = VkColorSpaceKHR(v.space); images[i] = Rc<N(Image)>(new N(Image)(info, 0u)); }
      auto view = [&](int i, uint32_t usage) { N(ImageViewKey) k = { }; k.viewType = VK_IMAGE_VIEW_TYPE_2D; k.usage = usage; k.format = images[i]->info().format; k.aspects = VK_IMAGE_ASPECT_COLOR_BIT; k.mipCount = 1u; k.layerCount = 1u; return images[i]->createView(k); };
      VkClearColorValue clear; std::memcpy(&clear, f.clear.data(), 16); auto rect = [](const Rect& q) { return VkRect2D { { q.x, q.y }, { q.w, q.h } }; };
      present(blitter, cmd, f.hud ? hud : HudPtr(), clear, view(1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), rect(f.dstRect), view(0, VK_IMAGE_USAGE_SAMPLED_BIT), rect(f.srcRect));
      stream("frames").push_back(stream("commands 0").size()); }
    g.f = &none; }
}

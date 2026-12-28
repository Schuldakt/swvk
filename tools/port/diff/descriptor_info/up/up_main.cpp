#include "../std.h"
#include "../api.h"
#define private public
#include "dxvk_device.h"
#undef private
std::string g_up_log; namespace dxvk { Logger::Logger(const std::string&):m_minLevel(LogLevel::None){} Logger::~Logger(){} void Logger::info(const std::string& s){ g_up_log=s; } Logger Logger::s_instance("none");
#define DESC DxvkDescriptor
#define INFO DxvkDescriptorUpdateInfo
#define FN up_run
#define LIST_MAKE DxvkDescriptorUpdateList list(&dev,in.setSize,in.n,infos);
#define LIST_RUN list.update(dst,ps);
#include "../body.inc"
}

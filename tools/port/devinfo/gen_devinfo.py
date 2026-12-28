import re,os
# Regenerates src/swtor-vk/device_info.{hxx,cxx} from upstream's dxvk_device_info.{h,cpp} and
# devinfo_body.cxx (the hand-written part). Run clang-format on the two outputs afterwards.
# The upstream clone is taken from $DXVK_DIR, default ~/Desktop/Repos/dxvk.
UP=os.path.join(os.environ.get('DXVK_DIR', os.path.expanduser('~/Desktop/Repos/dxvk')), 'src', 'dxvk', '')
R=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '')
h=open(UP+'dxvk_device_info.h').read()
c=open(UP+'dxvk_device_info.cpp').read()

def block(name):
    a=h.index('struct '+name+' {'); b=h.index('\n  };',a)
    return h[a:b]

def members(name):
    out=[]
    for m in re.finditer(r'^\s+(\w+)\s+(\w+)\s+=\s+(.*?);+\s*$',block(name),re.M):
        out.append((m.group(1),m.group(2),m.group(3)))
    return out

def emit_struct(name):
    lines=[]
    # VkBool32 members go last so that the structure has no padding between members
    for t,n,init in sorted(members(name),key=lambda m: m[0]=='VkBool32'):
        if t=='Version': lines.append('    Version driverVersion;')
        elif t=='VkBool32': lines.append('    VkBool32 %s = VK_FALSE;'%n)
        elif t=='VkExtensionProperties':
            ext=re.search(r'\((\w+)\)',init).group(1)
            lines.append('    VkExtensionProperties %s =\n      vk::makeExtension(%s);'%(n,ext))
        else:
            st=re.search(r'(VK_STRUCTURE_TYPE_\w+)',init).group(1)
            lines.append('    %s %s =\n      vk::makeStruct<%s>(%s);'%(t,n,t,st))
    return '\n'.join(lines)

feat=members('DxvkDeviceFeatures')
bool_feats={n for t,n,_ in feat if t=='VkBool32'}

hdr='''/// @file device_info.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Properties, features, extensions and queues of a Vulkan device
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_SWTOR_VK_DEVICE_INFO_HXX
#define SWVK_SWTOR_VK_DEVICE_INFO_HXX

#include <core/config>

#include <optional>
#include <span>
#include <string>
#include <vector>

#include <util/version.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

class SwvkInstance;

// clang-format off

/// @brief Device properties, with the extension structures the backend reads
struct SwvkDeviceInfo {
%s
};

/// @brief Device features
///
/// Extensions that have no feature structure are a plain @c VkBool32 that is set when the
/// extension is supported or enabled.
struct SwvkDeviceFeatures {
%s
};

/// @brief Memory types and heaps of a device
struct SwvkDeviceMemoryInfo {
    VkPhysicalDeviceMemoryProperties2 core =
      vk::makeStruct<VkPhysicalDeviceMemoryProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2);
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget =
      vk::makeStruct<VkPhysicalDeviceMemoryBudgetPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT);
};

/// @brief Device extensions the backend knows about
///
/// The spec version of an entry is 0 while the extension is not supported or not enabled.
struct SwvkDeviceExtensionInfo {
%s
};

/// @brief Properties of a queue family
struct SwvkDeviceQueueInfo {
    VkQueueFamilyProperties2 core =
      vk::makeStruct<VkQueueFamilyProperties2>(VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2);
    VkQueueFamilyOwnershipTransferPropertiesKHR ownershipTransfer =
      vk::makeStruct<VkQueueFamilyOwnershipTransferPropertiesKHR>(VK_STRUCTURE_TYPE_QUEUE_FAMILY_OWNERSHIP_TRANSFER_PROPERTIES_KHR);
};

// clang-format on

/// @brief Queue family and index of a device queue
struct SwvkDeviceQueueIndex {
    uint32t family = VK_QUEUE_FAMILY_IGNORED;
    uint32t index  = 0U;
};

/// @brief The queues the backend uses
struct SwvkDeviceQueueMapping {
    SwvkDeviceQueueIndex graphics;
    SwvkDeviceQueueIndex transfer;
    SwvkDeviceQueueIndex sparse;
};

/// @brief Device capability info
///
/// Queries what a physical device supports and works out the extensions, features and queues
/// to create a device with. The feature structures point at each other through @c pNext, so an
/// object can be neither copied nor moved.
class SwvkDeviceCapabilities {

  public:
    /// @param instance Instance the adapter belongs to
    /// @param adapter Physical device to query
    /// @param safeMode Leaves out features that have caused device creation to fail
    SwvkDeviceCapabilities(const SwvkInstance& instance,
                           VkPhysicalDevice    adapter,
                           bool                safeMode = false);
    ~SwvkDeviceCapabilities() = default;

    SwvkDeviceCapabilities(const SwvkDeviceCapabilities&)                    = delete;
    SwvkDeviceCapabilities(SwvkDeviceCapabilities&&)                         = delete;
    auto operator=(const SwvkDeviceCapabilities&) -> SwvkDeviceCapabilities& = delete;
    auto operator=(SwvkDeviceCapabilities&&) -> SwvkDeviceCapabilities&      = delete;

    /// @returns The features to enable, chained through @c pNext starting at @c core
    [[nodiscard]] auto getFeatures() const noexcept -> const SwvkDeviceFeatures& {
      return m_features_enabled;
    }

    [[nodiscard]] auto getProperties() const noexcept -> const SwvkDeviceInfo& {
      return m_properties;
    }

    [[nodiscard]] auto getMemoryInfo() const noexcept -> const SwvkDeviceMemoryInfo& {
      return m_memory;
    }

    [[nodiscard]] auto getQueueProperties(uint32t family) const noexcept
      -> const SwvkDeviceQueueInfo& {
      return m_queues_available[family];
    }

    [[nodiscard]] auto getQueueMapping() const noexcept -> SwvkDeviceQueueMapping {
      return m_queue_mapping;
    }

    /// @returns The extensions to enable when creating the device
    [[nodiscard]] auto getEnabledExtensions() const noexcept
      -> dakt::span<const VkExtensionProperties* const> {
      return m_extension_list;
    }

    /// @returns The queues to create with the device, with their priorities filled in
    [[nodiscard]] auto getEnabledQueues() const noexcept
      -> dakt::span<const VkDeviceQueueCreateInfo> {
      return m_queues_enabled;
    }

    /// @brief Checks whether the device supports everything the backend requires
    /// @returns Nothing if the device can be used, or the reason why it cannot
    [[nodiscard]] auto checkCompatibility() -> dakt::optional<dakt::string>;

    /// @brief Logs the device, its queues and memory, and the enabled extensions and features
    void logDeviceInfo();

    /// @brief Decodes a driver version number, which each vendor packs differently
    [[nodiscard]] static auto decodeDriverVersion(VkDriverId driverId, uint32t version) noexcept
      -> Version;

  private:
    SwvkDeviceInfo          m_properties;
    SwvkDeviceFeatures      m_features_supported;
    SwvkDeviceFeatures      m_features_enabled;
    SwvkDeviceExtensionInfo m_extensions_supported;
    SwvkDeviceExtensionInfo m_extensions_enabled;
    SwvkDeviceMemoryInfo    m_memory;
    SwvkDeviceQueueMapping  m_queue_mapping;

    bool m_has_mesh_shader            = false;
    bool m_has_mesh_shader_derivatives = false;
    bool m_has_fmask                 = false;

    dakt::vector<const VkExtensionProperties*> m_extension_list;
    dakt::vector<SwvkDeviceQueueInfo>          m_queues_available;
    dakt::vector<VkDeviceQueueCreateInfo>      m_queues_enabled;
    dakt::vector<float>                        m_queue_priorities;

    void initSupportedExtensions(const SwvkInstance& instance, VkPhysicalDevice adapter);
    void initSupportedFeatures(const SwvkInstance& instance, VkPhysicalDevice adapter);
    void initDeviceProperties(const SwvkInstance& instance, VkPhysicalDevice adapter);
    void initQueueProperties(const SwvkInstance& instance, VkPhysicalDevice adapter);
    void initMemoryProperties(const SwvkInstance& instance, VkPhysicalDevice adapter);

    void disableUnusedFeatures(const SwvkInstance& instance, bool safeMode);
    void disableUnusedDescriptorFeatures(const SwvkInstance& instance);
    void disableUnusedPresentFeatures(const SwvkInstance& instance);
    void disableUnusedSparseFeatures() noexcept;
    void enableFeaturesAndExtensions();
    void enableQueues();
    void enableQueue(SwvkDeviceQueueIndex queue);

    [[nodiscard]] auto findQueueFamily(VkQueueFlags mask, VkQueueFlags flags) const noexcept
      -> uint32t;
};

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_SWTOR_VK_DEVICE_INFO_HXX
'''%(emit_struct('DxvkDeviceInfo'),emit_struct('DxvkDeviceFeatures'),emit_struct('DxvkDeviceExtensionInfo'))
open(R+'src/swtor-vk/include/swtor-vk/device_info.hxx','w').write(hdr)

# chain lists
def macro_list(name):
    a=c.index('#define '+name); b=c.index('\n\n',a)
    return re.findall(r'HANDLE_(?:EXT|CORE)\((\w+)\)',c[a:b])
core=macro_list('CORE_VERSIONS'); extf=macro_list('EXTENSIONS_WITH_FEATURES'); extp=macro_list('EXTENSIONS_WITH_PROPERTIES')
chainF='\n'.join(['  chainStruct(nullptr, features.core, features.%s);'%n for n in core]+
                 ['  chainStruct(&extensions.%s, features.core, features.%s);'%(n,n) if n not in bool_feats else '  markExtension(extensions.%s, features.%s);'%(n,n) for n in extf])
chainP='\n'.join(['  chainStruct(nullptr, properties.core, properties.%s);'%n for n in core]+
                 ['  chainStruct(&extensions.%s, properties.core, properties.%s);'%(n,n) for n in extp])

# feature table
a=c.index('return {{',c.index('getFeatureList() {')); b=c.index('}};',a)
entries=[]
for line in c[a:b].split('\n')[1:]:
    line=line.strip()
    if not line: continue
    if line.startswith('/*') or line.startswith('*'):
        t=line.strip('/* ').strip()
        if t: entries.append('  // '+t)
        continue
    m=re.match(r'ENABLE_FEATURE\(([\w.]+), (\w+), (\w+)\)',line)
    if m:
        entries.append('  {\n   .extension = nullptr,\n   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.%s.%s; },\n   .required = %s, .name = "%s",\n  },'%(m.group(1),m.group(2),m.group(3),m.group(2))); continue
    m=re.match(r'ENABLE_EXT_FEATURE\((\w+), (\w+),\s+(\w+)\)',line)
    if m:
        entries.append('  {\n   .extension = &SwvkDeviceExtensionInfo::%s,\n   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.%s.%s; },\n   .required = %s, .name = "%s",\n  },'%(m.group(1),m.group(1),m.group(2),m.group(3),m.group(2))); continue
    m=re.match(r'ENABLE_EXT\((\w+), (\w+)\)',line)
    if m:
        entries.append('  {\n   .extension = &SwvkDeviceExtensionInfo::%s,\n   .feature = [](SwvkDeviceFeatures& features) noexcept -> VkBool32& { return features.%s; },\n   .required = %s, .name = "%s",\n  },'%(m.group(1),m.group(1),m.group(2),m.group(1))); continue
    raise SystemExit('unparsed: '+line)
n=sum(1 for e in entries if e.startswith('  {'))
print('features',n,'upstream',len(re.findall(r'^\s+ENABLE_\w+\(',c[a:b],re.M)))
src=open(os.path.dirname(os.path.abspath(__file__))+'/devinfo_body.cxx').read()
src=src.replace('@@CHAIN_FEATURES@@',chainF).replace('@@CHAIN_PROPERTIES@@',chainP).replace('@@FEATURES@@','\n'.join(entries))
open(R+'src/swtor-vk/device_info.cxx','w').write(src)

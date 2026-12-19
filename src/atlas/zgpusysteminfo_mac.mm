#include "zgpusysteminfo.h"
#include "zpagingmemory.h"

#import <Metal/Metal.h>
#include <mach/mach.h>
#include <sys/sysctl.h>

namespace nim {

ZGpuMemoryCapacityInfo detectSystemGpuMemoryCapacity()
{
  ZGpuMemoryCapacityInfo info;

  @autoreleasepool {
    NSArray<id<MTLDevice>>* devices = MTLCopyAllDevices();
    for (id<MTLDevice> device in devices) {
      const uint64_t capacityBytes = [device recommendedMaxWorkingSetSize];
      if (capacityBytes <= info.capacityBytes) {
        continue;
      }

      const char* deviceName = [[device name] UTF8String];
      info.capacityBytes = capacityBytes;
      info.hasUnifiedMemory = [device hasUnifiedMemory];
      info.source = QStringLiteral("Metal recommendedMaxWorkingSetSize");
      if (deviceName != nullptr && deviceName[0] != '\0') {
        info.source += QStringLiteral(" (");
        info.source += QString::fromUtf8(deviceName);
        info.source += QStringLiteral(")");
      }
    }
  }

  return info;
}

std::optional<ZPagingMemory> ZPagingMemory::sample()
{
  static const uint64_t physical = NSProcessInfo.processInfo.physicalMemory;
  task_vm_info_data_t info{};
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS ||
      count < TASK_VM_INFO_REV1_COUNT) {
    return {};
  }
  // A dispatch notification can arrive too late for a short export. Read the
  // current pressure level at the batch boundary, including the first batch.
  // The sysctl is optional. Keep the process guard if the OS omits this signal.
  int level = 0;
  size_t length = sizeof(level);
  const bool pressure = sysctlbyname("kern.memorystatus_vm_pressure_level", &level, &length, nullptr, 0) == 0 &&
                        length == sizeof(level) &&
                        (level == DISPATCH_MEMORYPRESSURE_WARN || level == DISPATCH_MEMORYPRESSURE_CRITICAL);
  // macOS reports a level, so use the transient reserve as the requested relief.
  return ZPagingMemory{physical,
                       info.phys_footprint,
                       pressure ? reserve(physical) : 0,
                       pressure && level == DISPATCH_MEMORYPRESSURE_CRITICAL};
}

} // namespace nim

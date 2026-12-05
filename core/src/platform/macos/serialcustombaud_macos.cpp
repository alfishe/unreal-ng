// Any baud rate on macOS: the IOSSIOSPEED ioctl (see serialcustombaud.h). iOS has neither IOKit's serial header nor
// serial devices an app may open

#include "platform/serialcustombaud.h"

#include <TargetConditionals.h>

#if TARGET_OS_IPHONE
bool SetCustomSerialBaud(int /*fd*/, uint32_t /*baud*/)
{
    return false;
}
#else
#include <IOKit/serial/ioss.h>
#include <sys/ioctl.h>

bool SetCustomSerialBaud(int fd, uint32_t baud)
{
    speed_t speed = static_cast<speed_t>(baud);
    return ::ioctl(fd, IOSSIOSPEED, &speed) == 0;
}
#endif

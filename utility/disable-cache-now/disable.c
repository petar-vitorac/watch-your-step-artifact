#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <sys/ioctl.h>

#define DEVICE_PATH "/dev/cache_control"

int control_cache(int cmd) {
    int fd = open(DEVICE_PATH, O_RDWR);
    if (fd < 0) {
        exit(0);
        return -1;
    }

    if (ioctl(fd, cmd) < 0) {
        close(fd);
        exit(0);
        return -1;
    }

    close(fd);
    return 0;
}

int disable_cache() {
  return control_cache(0);
}

int enable_cache() {
  return control_cache(1);
}

int main() {
    disable_cache();
}

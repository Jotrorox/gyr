/* <sys/resource.h> for gyr built with MSVC (src/win32/msvc.h): getrusage's
 * peak resident size alone (the peak working set, in kilobytes). */
#ifndef GYR_WIN32_SYS_RESOURCE_H
#define GYR_WIN32_SYS_RESOURCE_H

#define RUSAGE_SELF 0

struct rusage {
	long ru_maxrss;
};

int getrusage(int who, struct rusage *ru);

#endif

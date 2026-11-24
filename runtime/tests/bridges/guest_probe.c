/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * guest-probe: a guest program of the bridges boot test (tests/
 * android-bridges-test.sh), which builds it at test time against the
 * running image's own libc.so and libandroid.so (no NDK: the declarations
 * below are the NDK's stable C ABI of <android/sensor.h> and
 * <android/looper.h>).
 *
 *   guest-probe sensors [seconds]
 *       a client of the guest's sensor service: registers the
 *       accelerometer, magnetometer, gyroscope and barometer at 20 ms for
 *       the seconds given (default 10), then prints one line per sensor
 *       type (n 0: the sensor is missing or sent nothing):
 *         probe: type <t> events <n> last <v0> <v1> <v2> name <name>
 *
 *   guest-probe light [seconds]
 *       a client of the light sensor at 10 ms for the seconds given
 *       (default 10): a line for each new value, with the guest's
 *       CLOCK_REALTIME in ms when the probe got it:
 *         probe: light <value> at <ms>
 */
#include <stddef.h>
#include <stdint.h>

typedef struct ASensorManager ASensorManager;
typedef struct ASensor ASensor;
typedef struct ASensorEventQueue ASensorEventQueue;
typedef struct ALooper ALooper;

/* ASensorEvent (104 bytes) */
typedef struct {
	int32_t version;
	int32_t sensor;
	int32_t type;
	int32_t reserved0;
	int64_t timestamp;
	float data[16];
	uint32_t flags;
	int32_t reserved1[3];
} Event;

ASensorManager *ASensorManager_getInstanceForPackage(const char *package);
const ASensor *ASensorManager_getDefaultSensor(ASensorManager *manager, int type);
ASensorEventQueue *ASensorManager_createEventQueue(ASensorManager *manager, ALooper *looper, int ident,
						   void *callback, void *data);
int ASensorEventQueue_registerSensor(ASensorEventQueue *queue, const ASensor *sensor, int32_t period_us,
				     int64_t latency_us);
long ASensorEventQueue_getEvents(ASensorEventQueue *queue, Event *events, size_t count);
const char *ASensor_getName(const ASensor *sensor);
ALooper *ALooper_prepare(int opts);
int ALooper_pollOnce(int timeout_ms, int *fd, int *events, void **data);
int printf(const char *format, ...);
int fflush(void *stream);
long time(long *t);
struct timespec_ {
	long tv_sec;
	long tv_nsec;
};
int clock_gettime(int clock, struct timespec_ *ts);
int atoi(const char *s);
int strcmp(const char *a, const char *b);
void __libc_init(void *raw_args, void (*onexit)(void), int (*slingshot)(int, char **, char **),
		 const void *structors) __attribute__((noreturn));

enum { kTypes = 4 };
static const int kType[kTypes] = {1, 2, 4, 6}; /* accelerometer, magnetic field, gyroscope, pressure */

static int sensors(long seconds)
{
	ASensorManager *m = ASensorManager_getInstanceForPackage("com.android.shell");
	ALooper *looper = ALooper_prepare(1 /* ALOOPER_PREPARE_ALLOW_NON_CALLBACKS */);
	ASensorEventQueue *q = m && looper ? ASensorManager_createEventQueue(m, looper, 1, 0, 0) : 0;
	if (!q) {
		printf("probe: no sensor manager or queue\n");
		return 1;
	}
	const ASensor *sensor[kTypes] = {0};
	for (int i = 0; i < kTypes; i++) {
		sensor[i] = ASensorManager_getDefaultSensor(m, kType[i]);
		if (sensor[i] && ASensorEventQueue_registerSensor(q, sensor[i], 20000, 0) != 0)
			printf("probe: type %d not registered\n", kType[i]);
	}
	long n[kTypes] = {0};
	float last[kTypes][3] = {{0}};
	const long end = time(0) + seconds;
	while (time(0) < end) {
		int fd = 0, events = 0;
		void *data = 0;
		ALooper_pollOnce(200, &fd, &events, &data);
		Event ev[16];
		long got;
		while ((got = ASensorEventQueue_getEvents(q, ev, 16)) > 0) {
			for (long e = 0; e < got; e++) {
				for (int i = 0; i < kTypes; i++) {
					if (ev[e].type != kType[i])
						continue;
					n[i]++;
					for (int k = 0; k < 3; k++)
						last[i][k] = ev[e].data[k];
				}
			}
		}
	}
	for (int i = 0; i < kTypes; i++) {
		printf("probe: type %d events %ld last %.4f %.4f %.4f name %s\n", kType[i], n[i], (double)last[i][0],
		       (double)last[i][1], (double)last[i][2], sensor[i] ? ASensor_getName(sensor[i]) : "none");
	}
	return 0;
}

static long long realtime_ms(void)
{
	struct timespec_ ts = {0, 0};
	clock_gettime(0 /* CLOCK_REALTIME */, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int light(long seconds)
{
	ASensorManager *m = ASensorManager_getInstanceForPackage("com.android.shell");
	ALooper *looper = ALooper_prepare(1 /* ALOOPER_PREPARE_ALLOW_NON_CALLBACKS */);
	ASensorEventQueue *q = m && looper ? ASensorManager_createEventQueue(m, looper, 1, 0, 0) : 0;
	const ASensor *sensor = m ? ASensorManager_getDefaultSensor(m, 5 /* light */) : 0;
	if (!q || !sensor || ASensorEventQueue_registerSensor(q, sensor, 10000, 0) != 0) {
		printf("probe: no light sensor\n");
		return 1;
	}
	printf("probe: light registered (%s)\n", ASensor_getName(sensor));
	fflush(0);
	float last = -1;
	const long end = time(0) + seconds;
	while (time(0) < end) {
		int fd = 0, events = 0;
		void *data = 0;
		ALooper_pollOnce(200, &fd, &events, &data);
		Event ev[16];
		long got;
		while ((got = ASensorEventQueue_getEvents(q, ev, 16)) > 0) {
			const long long now = realtime_ms();
			for (long e = 0; e < got; e++) {
				if (ev[e].type != 5 || ev[e].data[0] == last)
					continue;
				last = ev[e].data[0];
				printf("probe: light %.0f at %lld\n", (double)last, now);
				fflush(0);
			}
		}
	}
	return 0;
}

int main(int argc, char **argv, char **envp)
{
	(void)envp;
	if (argc > 1 && strcmp(argv[1], "sensors") == 0)
		return sensors(argc > 2 ? atoi(argv[2]) : 10);
	if (argc > 1 && strcmp(argv[1], "light") == 0)
		return light(argc > 2 ? atoi(argv[2]) : 10);
	printf("usage: guest-probe sensors|light [seconds]\n");
	return 2;
}

/* The entry point (no NDK start file): bionic's __libc_init() with the
 * stack the kernel set up and no constructors of the program's own. */
static const void *const structors[6] __attribute__((used));

__attribute__((naked, noreturn)) void _start(void)
{
	__asm__ volatile("mov x0, sp\n\t"
			 "mov x1, xzr\n\t"
			 "adrp x2, main\n\t"
			 "add x2, x2, :lo12:main\n\t"
			 "adrp x3, structors\n\t"
			 "add x3, x3, :lo12:structors\n\t"
			 "b __libc_init\n\t");
}

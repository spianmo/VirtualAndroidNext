/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * guest-probe: a guest program of the bridges boot test (tests/
 * android-bridges-test.sh), which builds it at test time against the
 * running image's own libc.so, libm.so, libandroid.so and libaaudio.so
 * (no NDK: the declarations below are the NDK's stable C ABI of
 * <android/sensor.h>, <android/looper.h> and <aaudio/AAudio.h>).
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
 *
 *   guest-probe play [seconds] [rate] [channels]
 *       an AAudio output stream (S16, shared, default 3 s at 48000 Hz,
 *       2 channels) that plays a 1 kHz tone at half of full scale on every
 *       channel, written blocking; then
 *         probe: play rate <r> channels <c> frames <n> xruns <x> result <text>
 *   guest-probe record [seconds] [rate] [channels]
 *       an AAudio input stream (S16, shared, default 3 s at 48000 Hz, 1
 *       channel), read blocking; of what came after its first half
 *       second, channel 0's RMS, the share of its power at 1 kHz
 *       (Goertzel; a pure tone 1.0) and its 20 ms windows: those with an
 *       RMS of at least 1000 and at least 0.9 of their power at 1 kHz
 *       are "tonal":
 *         probe: record rate <r> channels <c> frames <n> rms <v> tone1k <f> windows <w> tonal <t> xruns <x> result <text>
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
/* <aaudio/AAudio.h> */
typedef struct AAudioStreamBuilderStruct AAudioStreamBuilder;
typedef struct AAudioStreamStruct AAudioStream;
enum { kAAudioOutput = 0, kAAudioInput = 1, kAAudioI16 = 1, kAAudioShared = 1 };
int32_t AAudio_createStreamBuilder(AAudioStreamBuilder **builder);
void AAudioStreamBuilder_setDirection(AAudioStreamBuilder *builder, int32_t direction);
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *builder, int32_t rate);
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *builder, int32_t channels);
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *builder, int32_t format);
void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder *builder, int32_t mode);
int32_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *builder, AAudioStream **stream);
int32_t AAudioStreamBuilder_delete(AAudioStreamBuilder *builder);
int32_t AAudioStream_requestStart(AAudioStream *stream);
int32_t AAudioStream_requestStop(AAudioStream *stream);
int32_t AAudioStream_close(AAudioStream *stream);
int32_t AAudioStream_write(AAudioStream *stream, const void *buffer, int32_t frames, int64_t timeout_ns);
int32_t AAudioStream_read(AAudioStream *stream, void *buffer, int32_t frames, int64_t timeout_ns);
int32_t AAudioStream_getSampleRate(AAudioStream *stream);
int32_t AAudioStream_getChannelCount(AAudioStream *stream);
int32_t AAudioStream_getXRunCount(AAudioStream *stream);
const char *AAudio_convertResultToText(int32_t result);
double sin(double x);
double cos(double x);
double sqrt(double x);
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

static const double kPi = 3.14159265358979323846;

static AAudioStream *open_stream(int32_t direction, int32_t rate, int32_t channels, int32_t *result)
{
	AAudioStreamBuilder *b = 0;
	AAudioStream *stream = 0;
	*result = AAudio_createStreamBuilder(&b);
	if (*result != 0)
		return 0;
	AAudioStreamBuilder_setDirection(b, direction);
	AAudioStreamBuilder_setSampleRate(b, rate);
	AAudioStreamBuilder_setChannelCount(b, channels);
	AAudioStreamBuilder_setFormat(b, kAAudioI16);
	AAudioStreamBuilder_setSharingMode(b, kAAudioShared);
	*result = AAudioStreamBuilder_openStream(b, &stream);
	AAudioStreamBuilder_delete(b);
	if (*result == 0 && (*result = AAudioStream_requestStart(stream)) != 0) {
		AAudioStream_close(stream);
		stream = 0;
	}
	return *result == 0 ? stream : 0;
}

enum { kChunk = 480, kMaxChannels = 2 };

static int play(long seconds, int32_t rate, int32_t channels)
{
	int32_t r = 0;
	AAudioStream *s = open_stream(kAAudioOutput, rate, channels, &r);
	if (!s) {
		printf("probe: play rate %d channels %d frames 0 xruns 0 result %s\n", rate, channels,
		       AAudio_convertResultToText(r));
		return 1;
	}
	rate = AAudioStream_getSampleRate(s);
	channels = AAudioStream_getChannelCount(s);
	if (channels < 1 || channels > kMaxChannels)
		channels = 1;
	static int16_t pcm[kChunk * kMaxChannels];
	long frames = 0;
	const long total = seconds * rate;
	double phase = 0;
	const double step = 2 * kPi * 1000.0 / rate;
	while (frames < total) {
		for (int i = 0; i < kChunk; i++) {
			const int16_t v = (int16_t)(16383 * sin(phase));
			for (int c = 0; c < channels; c++)
				pcm[i * channels + c] = v;
			phase += step;
			if (phase > 2 * kPi)
				phase -= 2 * kPi;
		}
		const int32_t n = AAudioStream_write(s, pcm, kChunk, 1000000000LL);
		if (n < 0) {
			r = n;
			break;
		}
		if (n < kChunk) /* a timeout: the stream does not move */
			r = -1;
		frames += n;
		if (r)
			break;
	}
	const int32_t xruns = AAudioStream_getXRunCount(s);
	AAudioStream_requestStop(s);
	AAudioStream_close(s);
	printf("probe: play rate %d channels %d frames %ld xruns %d result %s\n", rate, channels, frames, xruns,
	       r == -1 ? "timeout" : AAudio_convertResultToText(r));
	return r ? 1 : 0;
}

static int record(long seconds, int32_t rate, int32_t channels)
{
	int32_t r = 0;
	AAudioStream *s = open_stream(kAAudioInput, rate, channels, &r);
	if (!s) {
		printf("probe: record rate %d channels %d frames 0 rms 0 tone1k 0 windows 0 tonal 0 xruns 0 result %s\n", rate,
		       channels,
		       AAudio_convertResultToText(r));
		return 1;
	}
	rate = AAudioStream_getSampleRate(s);
	channels = AAudioStream_getChannelCount(s);
	if (channels < 1 || channels > kMaxChannels)
		channels = 1;
	static int16_t pcm[kChunk * kMaxChannels];
	long frames = 0, used = 0;
	const long total = seconds * rate, skip = rate / 2;
	/* Goertzel at 1 kHz over channel 0 after the first half second */
	const double coeff = 2 * cos(2 * kPi * 1000.0 / rate);
	double s1 = 0, s2 = 0, energy = 0;
	/* the same over 20 ms windows (whole periods of 1 kHz at these rates) */
	const long window = rate / 50;
	double w1 = 0, w2 = 0, wenergy = 0;
	long wframes = 0, windows = 0, tonal = 0;
	while (frames < total) {
		const int32_t n = AAudioStream_read(s, pcm, kChunk, 1000000000LL);
		if (n < 0) {
			r = n;
			break;
		}
		if (n == 0) {
			r = -1;
			break;
		}
		for (int i = 0; i < n; i++) {
			if (frames + i < skip)
				continue;
			const double x = pcm[i * channels];
			const double s0 = x + coeff * s1 - s2;
			s2 = s1;
			s1 = s0;
			energy += x * x;
			used++;
			const double v0 = x + coeff * w1 - w2;
			w2 = w1;
			w1 = v0;
			wenergy += x * x;
			if (++wframes == window) {
				const double wp = w1 * w1 + w2 * w2 - coeff * w1 * w2;
				const double share = wenergy > 0 ? 2 * wp / ((double)window * wenergy) : 0;
				windows++;
				if (share >= 0.9 && wenergy >= 1000.0 * 1000.0 * (double)window)
					tonal++;
				w1 = w2 = wenergy = 0;
				wframes = 0;
			}
		}
		frames += n;
	}
	const int32_t xruns = AAudioStream_getXRunCount(s);
	AAudioStream_requestStop(s);
	AAudioStream_close(s);
	const double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
	const double tone = energy > 0 && used > 0 ? 2 * power / ((double)used * energy) : 0;
	const double rms = used > 0 ? sqrt(energy / (double)used) : 0;
	printf("probe: record rate %d channels %d frames %ld rms %.1f tone1k %.3f windows %ld tonal %ld xruns %d result %s\n",
	       rate, channels, frames, rms, tone, windows, tonal, xruns, r == -1 ? "timeout" : AAudio_convertResultToText(r));
	return r ? 1 : 0;
}

int main(int argc, char **argv, char **envp)
{
	(void)envp;
	if (argc > 1 && strcmp(argv[1], "sensors") == 0)
		return sensors(argc > 2 ? atoi(argv[2]) : 10);
	if (argc > 1 && strcmp(argv[1], "light") == 0)
		return light(argc > 2 ? atoi(argv[2]) : 10);
	if (argc > 1 && (strcmp(argv[1], "play") == 0 || strcmp(argv[1], "record") == 0)) {
		const long seconds = argc > 2 ? atoi(argv[2]) : 3;
		const int32_t rate = argc > 3 ? atoi(argv[3]) : 48000;
		const int out = strcmp(argv[1], "play") == 0;
		const int32_t channels = argc > 4 ? atoi(argv[4]) : out ? 2 : 1;
		return out ? play(seconds, rate, channels) : record(seconds, rate, channels);
	}
	printf("usage: guest-probe sensors|light [seconds] | play|record [seconds] [rate] [channels]\n");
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

// Sound: DirectSound 8 played through SDL audio.
// The game's audio (Wwise) tries XAudio2 first, then DirectSound 8 (CoCreateInstance CLSID_DirectSound8); the video
// player asks DirectSoundCreate8. Here DirectSound is a small software mixer: secondary buffers are guest memory the
// game writes with Lock/Unlock; the SDL audio callback reads them at their play cursors, converts to float stereo at
// the device rate, mixes, and signals the position notifications (Wwise waits on those events to refill).
#include <SDL2/SDL.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include "rt64.h"
#include "imports64.h"

using namespace rt;

namespace
{
struct Buffer
{
	bool primary = false;
	uint8_t* data = nullptr;          // guest-visible memory
	uint32_t size = 0;
	uint32_t rate = 48000, channels = 2, bits = 16;
	bool isFloat = false;
	uint32_t blockAlign = 4;
	bool playing = false, looping = false;
	double pos = 0;                   // play cursor in frames (fractional: resampling)
	float gain = 1;
	std::vector<std::pair<uint32_t, uint64_t>> notify;   // byte offset, guest event handle
	uint64_t guestObj = 0, notifyObj = 0;
	std::atomic<int> refs{1};
};

std::mutex mu;
std::vector<Buffer*> buffers;
int deviceRate = 48000;
bool deviceOpen = false;

float sampleAt(const Buffer* b, uint32_t frame, uint32_t ch)
{
	const uint8_t* p = b->data + (size_t)frame * b->blockAlign;
	if (b->isFloat && b->bits == 32) return ((const float*)p)[ch];
	if (b->bits == 16) return ((const int16_t*)p)[ch] / 32768.0f;
	if (b->bits == 32) return ((const int32_t*)p)[ch] / 2147483648.0f;
	if (b->bits == 8) return (p[ch] - 128) / 128.0f;
	return 0;
}

// one output frame of a buffer as stereo
void frameStereo(const Buffer* b, uint32_t f, float& l, float& r)
{
	if (b->channels == 1) { l = r = sampleAt(b, f, 0); return; }
	l = sampleAt(b, f, 0);
	r = sampleAt(b, f, 1);
	if (b->channels >= 3) { float cn = sampleAt(b, f, 2) * 0.707f; l += cn; r += cn; }        // FL FR C (LFE) BL BR (SL SR)
	if (b->channels >= 6) { l += sampleAt(b, f, 4) * 0.5f; r += sampleAt(b, f, 5) * 0.5f; }
	if (b->channels >= 8) { l += sampleAt(b, f, 6) * 0.5f; r += sampleAt(b, f, 7) * 0.5f; }
}

void mix(float* out, int frames)
{
	memset(out, 0, sizeof(float) * 2 * frames);
	std::vector<uint64_t> signal;
	{
		std::lock_guard<std::mutex> l(mu);
		for (Buffer* b : buffers)
		{
			if (b->primary || !b->playing || !b->size || !b->blockAlign) continue;
			uint32_t total = b->size / b->blockAlign;
			double step = (double)b->rate / deviceRate;
			uint32_t startByte = (uint32_t)b->pos * b->blockAlign;
			for (int i = 0; i < frames; i++)
			{
				uint32_t f = (uint32_t)b->pos;
				if (f >= total) { if (!b->looping) { b->playing = false; break; } f %= total; b->pos -= total; }
				float sl, sr;
				frameStereo(b, f, sl, sr);
				out[2 * i] += sl * b->gain;
				out[2 * i + 1] += sr * b->gain;
				b->pos += step;
			}
			if (b->pos >= total && b->looping) b->pos -= total;
			uint32_t endByte = (uint32_t)b->pos * b->blockAlign;
			// position notifications passed over (with wrap-around)
			for (auto& n : b->notify)
			{
				if (n.first == 0xffffffffu) { if (!b->playing) signal.push_back(n.second); continue; }
				bool crossed = startByte <= endByte ? (n.first >= startByte && n.first < endByte) : (n.first >= startByte || n.first < endByte);
				if (crossed) signal.push_back(n.second);
			}
		}
	}
	float peak = 0;
	for (int i = 0; i < 2 * frames; i++) { out[i] = out[i] > 1 ? 1 : out[i] < -1 ? -1 : out[i]; peak = std::max(peak, std::fabs(out[i])); }
	// now and then: is anything audible coming through
	static int calls = 0, playingMax = 0;
	static float peakMax = 0;
	peakMax = std::max(peakMax, peak);
	{
		std::lock_guard<std::mutex> l(mu);
		int np = 0;
		for (Buffer* b : buffers) np += !b->primary && b->playing;
		playingMax = std::max(playingMax, np);
	}
	if (++calls % 1000 == 0) { log("audio: %d buffers playing, peak %.3f", playingMax, peakMax); peakMax = 0; playingMax = 0; }
	for (uint64_t h : signal) setEventHandle(h);
}

void sdlCallback(void*, Uint8* stream, int len) { mix((float*)stream, len / 8); }

void openDevice()
{
	if (deviceOpen) return;
	deviceOpen = true;
	bool ok = false;
	if (SDL_WasInit(SDL_INIT_AUDIO) || SDL_InitSubSystem(SDL_INIT_AUDIO) == 0)
	{
		SDL_AudioSpec want{}, have{};
		want.freq = 48000;
		want.format = AUDIO_F32SYS;
		want.channels = 2;
		want.samples = 512;
		want.callback = sdlCallback;
		SDL_AudioDeviceID dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
		if (dev && have.format == AUDIO_F32SYS && have.channels == 2)
		{
			deviceRate = have.freq;
			SDL_PauseAudioDevice(dev, 0);
			ok = true;
			log("audio: SDL %s, %d Hz, %d frames", SDL_GetCurrentAudioDriver(), have.freq, have.samples);
		}
		else log("audio: SDL device failed (%s)", SDL_GetError());
	}
	if (!ok)
	{
		// no sound device: a clock keeps the cursors moving (the game waits for them)
		std::thread([] {
			std::vector<float> scratch(2 * 480);
			for (;;) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); mix(scratch.data(), 480); }
		}).detach();
	}
}

Buffer* bufOf(CPU* c) { return (Buffer*)(uintptr_t)guest::load<uint64_t>(arg(c, 0) + 8); }

uint64_t object(uint64_t vt, void* host)
{
	uint64_t* o = (uint64_t*)calloc(2, 8);
	o[0] = vt;
	o[1] = (uint64_t)(uintptr_t)host;
	return (uint64_t)(uintptr_t)o;
}

uint64_t vtable(const char* iface, const std::vector<imports::HostFn>& fns)
{
	uint64_t* t = (uint64_t*)calloc(fns.size(), 8);
	for (size_t i = 0; i < fns.size(); i++) t[i] = imports::addDynamic("dsound", std::string(iface) + "#" + std::to_string(i), fns[i], 0);
	return (uint64_t)(uintptr_t)t;
}

bool guidIs(uint64_t g, uint32_t d1) { return g && guest::load<uint32_t>(g) == d1; }
void ok(CPU* c) { ret(c, 0); }
void notImpl(CPU* c) { ret(c, 0x80004001u); }

uint64_t notifyVtbl();

uint32_t release(CPU* c)
{
	Buffer* b = bufOf(c);
	int n = --b->refs;
	if (n == 0)
	{
		std::lock_guard<std::mutex> l(mu);
		b->playing = false;   // kept: the guest may still hold the notify object; the memory is small
	}
	return n < 0 ? 0 : (uint32_t)n;
}

uint64_t bufferVtbl()
{
	static uint64_t vt = vtable("IDirectSoundBuffer8", {
		[](CPU* c) {                                                      // QueryInterface
			Buffer* b = bufOf(c);
			uint64_t iid = arg(c, 1);
			if (guidIs(iid, 0xb0210783))                                  // IID_IDirectSoundNotify
			{
				if (!b->notifyObj) b->notifyObj = object(notifyVtbl(), b);
				b->refs++;
				guest::store<uint64_t>(arg(c, 2), b->notifyObj);
				ret(c, 0);
				return;
			}
			b->refs++;
			guest::store<uint64_t>(arg(c, 2), arg(c, 0));                 // IDirectSoundBuffer(8), IUnknown
			ret(c, 0);
		},
		[](CPU* c) { ret(c, (uint64_t)++bufOf(c)->refs); },
		[](CPU* c) { ret(c, release(c)); },
		[](CPU* c) {                                                      // GetCaps(DSBCAPS*)
			Buffer* b = bufOf(c);
			uint8_t* caps = ptr<uint8_t>(arg(c, 1));
			*(uint32_t*)(caps + 4) = b->primary ? 1 : 0x10000;            // flags: PRIMARYBUFFER / GETCURRENTPOSITION2
			*(uint32_t*)(caps + 8) = b->size;
			*(uint32_t*)(caps + 12) = 0;
			*(uint32_t*)(caps + 16) = 0;
			ret(c, 0);
		},
		[](CPU* c) {                                                      // GetCurrentPosition(play*, write*)
			Buffer* b = bufOf(c);
			uint32_t play, write;
			{
				std::lock_guard<std::mutex> l(mu);
				play = b->blockAlign ? ((uint32_t)b->pos * b->blockAlign) % (b->size ? b->size : 1) : 0;
				uint32_t ahead = (b->rate / 100) * b->blockAlign;          // 10 ms: what the mixer may already have read
				write = b->size ? (play + ahead) % b->size : 0;
			}
			if (arg(c, 1)) guest::store<uint32_t>(arg(c, 1), play);
			if (arg(c, 2)) guest::store<uint32_t>(arg(c, 2), write);
			ret(c, 0);
		},
		[](CPU* c) {                                                      // GetFormat(WAVEFORMATEX*, size, written*)
			Buffer* b = bufOf(c);
			uint8_t w[18] = {};
			*(uint16_t*)w = b->isFloat ? 3 : 1;
			*(uint16_t*)(w + 2) = (uint16_t)b->channels;
			*(uint32_t*)(w + 4) = b->rate;
			*(uint32_t*)(w + 8) = b->rate * b->blockAlign;
			*(uint16_t*)(w + 12) = (uint16_t)b->blockAlign;
			*(uint16_t*)(w + 14) = (uint16_t)b->bits;
			uint32_t n = (uint32_t)arg(c, 2) < 18 ? (uint32_t)arg(c, 2) : 18;
			if (arg(c, 1)) memcpy(ptr<void>(arg(c, 1)), w, n);
			if (arg(c, 3)) guest::store<uint32_t>(arg(c, 3), 18);
			ret(c, 0);
		},
		[](CPU* c) { if (arg(c, 1)) guest::store<int32_t>(arg(c, 1), (int32_t)std::lround(2000 * std::log10(std::max(bufOf(c)->gain, 1e-5f)))); ret(c, 0); },   // GetVolume
		[](CPU* c) { if (arg(c, 1)) guest::store<int32_t>(arg(c, 1), 0); ret(c, 0); },                         // GetPan
		[](CPU* c) { if (arg(c, 1)) guest::store<uint32_t>(arg(c, 1), bufOf(c)->rate); ret(c, 0); },           // GetFrequency
		[](CPU* c) {                                                      // GetStatus
			Buffer* b = bufOf(c);
			uint32_t s = 0;
			{ std::lock_guard<std::mutex> l(mu); if (b->playing) s = 1 | (b->looping ? 4 : 0); }
			if (arg(c, 1)) guest::store<uint32_t>(arg(c, 1), s);
			ret(c, 0);
		},
		[](CPU* c) { ret(c, 0x88780082u); },                              // Initialize: DSERR_ALREADYINITIALIZED
		[](CPU* c) {                                                      // Lock(off, bytes, p1*, b1*, p2*, b2*, flags)
			Buffer* b = bufOf(c);
			uint32_t off = (uint32_t)arg(c, 1), bytes = (uint32_t)arg(c, 2), flags = (uint32_t)arg(c, 7);
			if (!b->size) { ret(c, 0x80070057u); return; }
			if (flags & 1)                                                // DSBLOCK_FROMWRITECURSOR
			{
				std::lock_guard<std::mutex> l(mu);
				off = ((uint32_t)b->pos * b->blockAlign + (b->rate / 100) * b->blockAlign) % b->size;
			}
			if (flags & 2) { off = 0; bytes = b->size; }                  // DSBLOCK_ENTIREBUFFER
			off %= b->size;
			if (bytes > b->size) bytes = b->size;
			uint32_t first = std::min(bytes, b->size - off);
			guest::store<uint64_t>(arg(c, 3), (uint64_t)(uintptr_t)(b->data + off));
			guest::store<uint32_t>(arg(c, 4), first);
			if (arg(c, 5)) guest::store<uint64_t>(arg(c, 5), bytes > first ? (uint64_t)(uintptr_t)b->data : 0);
			if (arg(c, 6)) guest::store<uint32_t>(arg(c, 6), bytes - first);
			ret(c, 0);
		},
		[](CPU* c) {                                                      // Play(reserved, priority, flags)
			Buffer* b = bufOf(c);
			openDevice();
			std::lock_guard<std::mutex> l(mu);
			b->playing = true;
			b->looping = (arg(c, 3) & 1) != 0;
			static int n = 0;
			if (n++ < 10) log("audio: play %s buffer (%u bytes)%s", b->primary ? "primary" : "secondary", b->size, b->looping ? ", looping" : "");
			ret(c, 0);
		},
		[](CPU* c) {                                                      // SetCurrentPosition(bytes)
			Buffer* b = bufOf(c);
			std::lock_guard<std::mutex> l(mu);
			if (b->blockAlign) b->pos = (double)((uint32_t)arg(c, 1) / b->blockAlign);
			ret(c, 0);
		},
		[](CPU* c) {                                                      // SetFormat(WAVEFORMATEX*): the primary buffer
			const uint8_t* w = ptr<const uint8_t>(arg(c, 1));
			if (w) log("audio: primary format %u Hz, %u ch, %u bits", *(const uint32_t*)(w + 4), *(const uint16_t*)(w + 2), *(const uint16_t*)(w + 14));
			ret(c, 0);
		},
		[](CPU* c) {                                                      // SetVolume(hundredths of dB, <= 0)
			Buffer* b = bufOf(c);
			int32_t v = (int32_t)arg(c, 1);
			b->gain = v <= -10000 ? 0 : std::pow(10.0f, v / 2000.0f);
			ret(c, 0);
		},
		ok,                                                               // SetPan
		[](CPU* c) {                                                      // SetFrequency
			Buffer* b = bufOf(c);
			if ((uint32_t)arg(c, 1)) b->rate = (uint32_t)arg(c, 1);
			ret(c, 0);
		},
		[](CPU* c) {                                                      // Stop
			Buffer* b = bufOf(c);
			std::vector<uint64_t> sig;
			{
				std::lock_guard<std::mutex> l(mu);
				b->playing = false;
				for (auto& n : b->notify) if (n.first == 0xffffffffu) sig.push_back(n.second);
			}
			for (uint64_t h : sig) setEventHandle(h);
			ret(c, 0);
		},
		ok,                                                               // Unlock: the data is already in place
		ok,                                                               // Restore
		[](CPU* c) { ret(c, 0x80004001u); },                              // SetFX
		[](CPU* c) { ret(c, 0); },                                        // AcquireResources
		[](CPU* c) { ret(c, 0x80004002u); },                              // GetObjectInPath
	});
	return vt;
}

uint64_t notifyVtbl()
{
	static uint64_t vt = vtable("IDirectSoundNotify", {
		[](CPU* c) { Buffer* b = bufOf(c); b->refs++; guest::store<uint64_t>(arg(c, 2), b->guestObj); ret(c, 0); },
		[](CPU* c) { ret(c, (uint64_t)++bufOf(c)->refs); },
		[](CPU* c) { ret(c, release(c)); },
		[](CPU* c) {                                                      // SetNotificationPositions(n, DSBPOSITIONNOTIFY*)
			Buffer* b = bufOf(c);
			uint32_t n = (uint32_t)arg(c, 1);
			uint64_t p = arg(c, 2);
			std::lock_guard<std::mutex> l(mu);
			b->notify.clear();
			for (uint32_t i = 0; i < n; i++) b->notify.push_back({guest::load<uint32_t>(p + 16 * i), guest::load<uint64_t>(p + 16 * i + 8)});
			ret(c, 0);
		},
	});
	return vt;
}

uint64_t dsoundVtbl()
{
	static uint64_t vt = vtable("IDirectSound8", {
		[](CPU* c) { guest::store<uint64_t>(arg(c, 2), arg(c, 0)); ret(c, 0); },   // QueryInterface: IDirectSound(8)
		[](CPU* c) { ret(c, 1); },
		[](CPU* c) { ret(c, 1); },
		[](CPU* c) {                                                      // CreateSoundBuffer(DSBUFFERDESC*, out, outer)
			const uint8_t* d = ptr<const uint8_t>(arg(c, 1));
			uint32_t flags = *(const uint32_t*)(d + 4), bytes = *(const uint32_t*)(d + 8);
			uint64_t wfx = *(const uint64_t*)(d + 16);
			auto* b = new Buffer();
			b->primary = (flags & 1) != 0;
			if (wfx)
			{
				const uint8_t* w = ptr<const uint8_t>(wfx);
				uint16_t tag = *(const uint16_t*)w;
				b->channels = *(const uint16_t*)(w + 2);
				b->rate = *(const uint32_t*)(w + 4);
				b->blockAlign = *(const uint16_t*)(w + 12);
				b->bits = *(const uint16_t*)(w + 14);
				b->isFloat = tag == 3;
				if (tag == 0xfffe && *(const uint16_t*)(w + 16) >= 22) b->isFloat = *(const uint32_t*)(w + 24) == 3;   // EXTENSIBLE: SubFormat.Data1
			}
			if (!b->primary)
			{
				b->size = bytes;
				b->data = (uint8_t*)calloc(bytes ? bytes : 1, 1);
			}
			b->guestObj = object(bufferVtbl(), b);
			{ std::lock_guard<std::mutex> l(mu); buffers.push_back(b); }
			log("audio: %s buffer, %u bytes, %u Hz, %u ch, %u bits%s, flags %x", b->primary ? "primary" : "secondary", bytes, b->rate, b->channels,
				b->bits, b->isFloat ? " float" : "", flags);
			guest::store<uint64_t>(arg(c, 2), b->guestObj);
			ret(c, 0);
		},
		[](CPU* c) {                                                      // GetCaps(DSCAPS*)
			uint8_t* caps = ptr<uint8_t>(arg(c, 1));
			uint32_t size = *(uint32_t*)caps;
			memset(caps + 4, 0, size > 4 ? size - 4 : 0);
			*(uint32_t*)(caps + 4) = 0x0f00 | 0x0400;                     // continuous rates, 16/8-bit, stereo/mono
			*(uint32_t*)(caps + 8) = 100;                                 // min secondary rate
			*(uint32_t*)(caps + 12) = 200000;
			ret(c, 0);
		},
		notImpl,                                                          // DuplicateSoundBuffer
		ok,                                                               // SetCooperativeLevel
		ok,                                                               // Compact
		[](CPU* c) { if (arg(c, 1)) guest::store<uint32_t>(arg(c, 1), 4); ret(c, 0); },   // GetSpeakerConfig: DSSPEAKER_STEREO
		ok,                                                               // SetSpeakerConfig
		ok,                                                               // Initialize
		[](CPU* c) { if (arg(c, 1)) guest::store<uint32_t>(arg(c, 1), 0); ret(c, 0); },   // VerifyCertification
	});
	return vt;
}
}

namespace rt
{
// CoCreateInstance(CLSID_DirectSound8 / CLSID_DirectSound): the object, or 0 for other classes
uint64_t createDirectSound(uint32_t clsidData1)
{
	if (clsidData1 != 0x3901cc3f && clsidData1 != 0x47d4d946) return 0;
	static uint64_t obj = object(dsoundVtbl(), nullptr);
	return obj;
}
}

IMPORT_AS(DSOUND, DirectSoundCreate8, "#11")
{
	log("DirectSoundCreate8");
	guest::store<uint64_t>(arg(c, 1), rt::createDirectSound(0x3901cc3f));
	ret(c, 0);
}

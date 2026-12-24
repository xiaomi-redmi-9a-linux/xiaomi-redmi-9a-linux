/*
 * Minimal throwaway HIDL responder for
 * android.hardware.configstore@1.0::ISurfaceFlingerConfigs/default.
 *
 * PowerVR's Vulkan driver waits for this legacy HIDL service during
 * vkGetPhysicalDeviceSurfaceCapabilitiesKHR; the A16/A10 hybrid rootfs has
 * no configstore HAL service.  R&D only: runs under /tmp in a private mount
 * namespace, never installed into /system or an image.
 *
 * ABI declarations mirror AOSP libhidlbase / configstore@1.0 exactly.
 */
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <string>

#include <pthread.h>

extern "C" int nanosleep(const struct timespec* req, struct timespec* rem);

/* Work around A10 linker64 / A16 libc.so TlsModule struct mismatch in
 * __init_static_tls when libutils spawns binder pool threads; we service
 * /dev/hwbinder directly on the main thread via IPCThreadState::joinThreadPool. */
extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attr,
			      void* (*start_routine)(void*), void* arg)
{
	(void)thread;
	(void)attr;
	(void)start_routine;
	(void)arg;
	return 0;
}

extern "C" void* _ZN7android8hardware14IPCThreadState4selfEv();
extern "C" void _ZN7android8hardware14IPCThreadState14joinThreadPoolEb(
	void* self, bool isMain);

/* Interpose libbase WaitForProperty so registerAsService does not block waiting
 * for Android init's hwservicemanager.ready property on Alpine Linux. */
extern "C" bool
_ZN7android4base15WaitForPropertyERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEES9_NS1_6chrono8durationIxNS1_5ratioILl1ELl1000EEEEE(
	const std::string&, const std::string&, int64_t)
{
	return true;
}

namespace android {

class RefBase {
public:
	void incStrong(const void* id) const;
	void decStrong(const void* id) const;
	RefBase();
	virtual ~RefBase();

protected:
	virtual void onFirstRef();
	virtual void onLastStrongRef(const void* id);
	virtual bool onIncStrongAttempted(uint32_t flags, const void* id);
	virtual void onLastWeakRef(const void* id);

private:
	void* const mRefs;
};

template <typename T>
class sp {
public:
	sp() : m_ptr(nullptr) {}
	explicit sp(T* p) : m_ptr(p) { if (m_ptr) m_ptr->incStrong(this); }
	sp(const sp& o) : m_ptr(o.m_ptr) { if (m_ptr) m_ptr->incStrong(this); }
	template <typename U>
	sp(const sp<U>& o) : m_ptr(o.get()) { if (m_ptr) m_ptr->incStrong(this); }
	~sp() { if (m_ptr) m_ptr->decStrong(this); }

	sp& operator=(const sp& o)
	{
		if (o.m_ptr) o.m_ptr->incStrong(this);
		if (m_ptr) m_ptr->decStrong(this);
		m_ptr = o.m_ptr;
		return *this;
	}
	T* get() const { return m_ptr; }
	T* operator->() const { return m_ptr; }
	operator bool() const { return m_ptr != nullptr; }

private:
	T* m_ptr;
};

namespace hardware {

struct IBinder;
struct hidl_string {
	const char* mBuffer;
	size_t mSize;
	bool mOwnsBuffer;
	hidl_string() : mBuffer(nullptr), mSize(0), mOwnsBuffer(false) {}
};

template <typename T>
struct hidl_vec {
	T* m_data;
	size_t m_size;
	hidl_vec() : m_data(nullptr), m_size(0) {}
	hidl_vec(T* d, size_t s) : m_data(d), m_size(s) {}
};

template <typename T, size_t N, typename...>
struct hidl_array {
	uint8_t mStorage[sizeof(T) * N];
};

struct hidl_handle {
	const void* mNativeHandle;
};

struct hidl_death_recipient : public virtual RefBase {
	virtual ~hidl_death_recipient() {}
};

class IInterface {
public:
	virtual bool isRemote() const { return false; }
};

} // namespace hardware

namespace hidl {
namespace base {
namespace V1_0 {

struct DebugInfo {
	hardware::hidl_string description;
	int32_t hidlVersionMajor;
	int32_t hidlVersionMinor;
	int32_t hidlVersionMicro;
};

struct IBase : public ::android::hardware::IInterface, public virtual RefBase {
	static const char* descriptor;
	virtual void interfaceChain(
		std::function<void(const hardware::hidl_vec<hardware::hidl_string>&)>);
	virtual void debug(const hardware::hidl_handle&,
			   const hardware::hidl_vec<hardware::hidl_string>&);
	virtual void interfaceDescriptor(
		std::function<void(const hardware::hidl_string&)>);
	virtual void getHashChain(
		std::function<void(const hardware::hidl_vec<
				   hardware::hidl_array<uint8_t, 32>>&)>);
	virtual void setHALInstrumentation();
	virtual bool linkToDeath(
		const sp<hardware::hidl_death_recipient>&, uint64_t);
	virtual void ping();
	virtual void getDebugInfo(std::function<void(const DebugInfo&)>);
	virtual void notifySyspropsChanged();
	virtual bool unlinkToDeath(
		const sp<hardware::hidl_death_recipient>&);
	virtual ~IBase() = default;
};

} // namespace V1_0
} // namespace base
} // namespace hidl

namespace hardware {
namespace configstore {
namespace V1_0 {

struct OptionalBool {
	bool value;
	bool specified;
};
struct OptionalInt64 {
	int64_t value;
	bool specified;
};
struct OptionalUInt64 {
	uint64_t value;
	bool specified;
};

struct HidlReturnVoid {
	uint64_t raw[5];
	HidlReturnVoid() : raw{} {}
};

struct ISurfaceFlingerConfigs : public ::android::hidl::base::V1_0::IBase {
	static const char* descriptor;
	virtual void interfaceChain(
		std::function<void(const hardware::hidl_vec<hardware::hidl_string>&)>) override;
	virtual void debug(const hardware::hidl_handle&,
			   const hardware::hidl_vec<hardware::hidl_string>&) override;
	virtual void interfaceDescriptor(
		std::function<void(const hardware::hidl_string&)>) override;
	virtual void getHashChain(
		std::function<void(const hardware::hidl_vec<
				   hardware::hidl_array<uint8_t, 32>>&)>) override;
	virtual void setHALInstrumentation() override;
	virtual bool linkToDeath(
		const sp<hardware::hidl_death_recipient>&, uint64_t) override;
	virtual void ping() override;
	virtual void notifySyspropsChanged() override;
	virtual bool unlinkToDeath(
		const sp<hardware::hidl_death_recipient>&) override;
	virtual HidlReturnVoid vsyncEventPhaseOffsetNs(
		std::function<void(const OptionalInt64&)> cb) = 0;
	virtual HidlReturnVoid vsyncSfEventPhaseOffsetNs(
		std::function<void(const OptionalInt64&)> cb) = 0;
	virtual HidlReturnVoid useContextPriority(
		std::function<void(const OptionalBool&)> cb) = 0;
	virtual HidlReturnVoid hasWideColorDisplay(
		std::function<void(const OptionalBool&)> cb) = 0;
	virtual HidlReturnVoid hasHDRDisplay(
		std::function<void(const OptionalBool&)> cb) = 0;
	virtual HidlReturnVoid presentTimeOffsetFromVSyncNs(
		std::function<void(const OptionalInt64&)> cb) = 0;
	virtual HidlReturnVoid useHwcForRGBtoYUV(
		std::function<void(const OptionalBool&)> cb) = 0;
	virtual HidlReturnVoid maxVirtualDisplaySize(
		std::function<void(const OptionalUInt64&)> cb) = 0;
	virtual HidlReturnVoid hasSyncFramework(
		std::function<void(const OptionalBool&)> cb) = 0;
	virtual HidlReturnVoid useVrFlinger(
		std::function<void(const OptionalBool&)> cb) = 0;
	virtual HidlReturnVoid maxFrameBufferAcquiredBuffers(
		std::function<void(const OptionalInt64&)> cb) = 0;
	virtual HidlReturnVoid startGraphicsAllocatorService(
		std::function<void(const OptionalBool&)> cb) = 0;
};

class BnHwSurfaceFlingerConfigs;

} // namespace V1_0
} // namespace configstore
} // namespace hardware
} // namespace android

/* Generated configstore@1.0.so exports ISurfaceFlingerConfigs::registerAsService,
 * which constructs a BnHwSurfaceFlingerConfigs and calls
 * registerAsServiceInternal with it. */
extern "C" int
_ZN7android8hardware11configstore4V1_022ISurfaceFlingerConfigs17registerAsServiceERKNSt3__112basic_stringIcNS4_11char_traitsIcEENS4_9allocatorIcEEEE(
	const void* self, const std::string& name);

namespace {

using namespace android::hardware::configstore::V1_0;

struct Configs : public ISurfaceFlingerConfigs {
#define RD_UNSPECIFIED(method, Type)                                           \
	HidlReturnVoid method(std::function<void(const Type&)> cb) override    \
	{                                                                      \
		fprintf(stderr, "rd-configstore: %s\n", #method);                  \
		Type v{};                                                          \
		v.specified = false;                                               \
		void* f = *reinterpret_cast<void**>(                               \
			reinterpret_cast<char*>(&cb) + 0x20);                      \
		if (f) {                                                           \
			using Fn = void (*)(void*, const Type&);                   \
			auto* vt = *reinterpret_cast<Fn**>(f);                     \
			vt[6](f, v);                                               \
		}                                                                  \
		return HidlReturnVoid{};                                           \
	}
	RD_UNSPECIFIED(vsyncEventPhaseOffsetNs, OptionalInt64)
	RD_UNSPECIFIED(vsyncSfEventPhaseOffsetNs, OptionalInt64)
	RD_UNSPECIFIED(useContextPriority, OptionalBool)
	RD_UNSPECIFIED(hasWideColorDisplay, OptionalBool)
	RD_UNSPECIFIED(hasHDRDisplay, OptionalBool)
	RD_UNSPECIFIED(presentTimeOffsetFromVSyncNs, OptionalInt64)
	RD_UNSPECIFIED(useHwcForRGBtoYUV, OptionalBool)
	RD_UNSPECIFIED(maxVirtualDisplaySize, OptionalUInt64)
	RD_UNSPECIFIED(hasSyncFramework, OptionalBool)
	RD_UNSPECIFIED(useVrFlinger, OptionalBool)
	RD_UNSPECIFIED(maxFrameBufferAcquiredBuffers, OptionalInt64)
	RD_UNSPECIFIED(startGraphicsAllocatorService, OptionalBool)
#undef RD_UNSPECIFIED
};

} // namespace

/* Minimal bionic _start: no crtbegin_dynamic.o on the hybrid rootfs. */
extern "C" void __libc_init(void*, void (*)(), int (*)(int, char**, char**),
			    const void*);
extern "C" void _start();
__asm__(
	".section .data,\"aw\",%progbits\n"
	".balign 8\n"
	"rd_structors:\n"
	".quad 0, 0, 0\n"
	".text\n"
	".balign 4\n"
	".global _start\n"
	".type _start,%function\n"
	"_start:\n"
	"  mov x0, sp\n"
	"  mov x1, #0\n"
	"  adrp x2, main\n"
	"  add x2, x2, :lo12:main\n"
	"  adrp x3, rd_structors\n"
	"  add x3, x3, :lo12:rd_structors\n"
	"  bl __libc_init\n"
);

int main()
{
	using namespace android::hardware::configstore::V1_0;
	android::sp<ISurfaceFlingerConfigs> impl(new Configs());

	fprintf(stderr, "rd-configstore: constructed impl\n");
	std::string name = "default";
	int status =
		_ZN7android8hardware11configstore4V1_022ISurfaceFlingerConfigs17registerAsServiceERKNSt3__112basic_stringIcNS4_11char_traitsIcEENS4_9allocatorIcEEEE(
			impl.get(), name);
	fprintf(stderr, "rd-configstore: registerAsService status=%d\n", status);
	void* ipc = _ZN7android8hardware14IPCThreadState4selfEv();
	_ZN7android8hardware14IPCThreadState14joinThreadPoolEb(ipc, true);
	for (;;) {
		struct timespec ts = { 3600, 0 };
		nanosleep(&ts, nullptr);
	}
}

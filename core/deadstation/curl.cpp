// libcurl opened at run time, not linked: the H700 handhelds have no libcurl.so.4 and a binary that needs it would not start
// there. On the Brick the device's library is opened as it was linked before. Without it every call fails (curl_easy_init
// gives nullptr) and says why: the Recomp Store's download shows its error. The functions DeadUI's downloads
// (ui/src/download.cpp) call, under libcurl's own names (as Deadcast's core/deadcast/curl.cpp).
#define CURL_DISABLE_TYPECHECK
#include <curl/curl.h>

#include "log.h"

#include <cstdarg>
#include <dlfcn.h>
#include <mutex>
#include <type_traits>

namespace
{

struct Api
{
	CURL *(*easy_init)();
	CURLcode (*easy_setopt)(CURL *, CURLoption, ...);
	CURLcode (*easy_perform)(CURL *);
	void (*easy_cleanup)(CURL *);
	CURLcode (*easy_getinfo)(CURL *, CURLINFO, ...);
	const char *(*easy_strerror)(CURLcode);
};

// nullptr without the library or one of its functions (logged once)
const Api *api()
{
	static Api a;
	static bool ok;
	static std::once_flag once;
	std::call_once(once, [] {
		void *lib = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
		if (lib == nullptr)
		{
			DS_LOG("libcurl: %s: nothing can be downloaded", dlerror());
			return;
		}
		bool all = true;
		const auto get = [&](auto& fn, const char *name) {
			fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib, name));
			if (fn == nullptr)
			{
				DS_LOG("libcurl: no %s: nothing can be downloaded", name);
				all = false;
			}
		};
		get(a.easy_init, "curl_easy_init");
		get(a.easy_setopt, "curl_easy_setopt");
		get(a.easy_perform, "curl_easy_perform");
		get(a.easy_cleanup, "curl_easy_cleanup");
		get(a.easy_getinfo, "curl_easy_getinfo");
		get(a.easy_strerror, "curl_easy_strerror");
		ok = all;
	});
	return ok ? &a : nullptr;
}

}

// Every option and info takes one argument, a long, a pointer or a curl_off_t: all 64 bits in one AArch64 argument slot,
// passed on as they came. CURLoption and CURLINFO are int-sized enums, as libcurl's own va_start takes them.
#pragma clang diagnostic ignored "-Wvarargs"
extern "C" {

CURL *curl_easy_init()
{
	const Api *a = api();
	return a != nullptr ? a->easy_init() : nullptr;
}

CURLcode curl_easy_setopt(CURL *curl, CURLoption option, ...)
{
	const Api *a = api();
	if (a == nullptr)
		return CURLE_FAILED_INIT;
	va_list args;
	va_start(args, option);
	void *value = va_arg(args, void *);
	va_end(args);
	return a->easy_setopt(curl, option, value);
}

CURLcode curl_easy_perform(CURL *curl)
{
	const Api *a = api();
	return a != nullptr ? a->easy_perform(curl) : CURLE_FAILED_INIT;
}

void curl_easy_cleanup(CURL *curl)
{
	if (const Api *a = api())
		a->easy_cleanup(curl);
}

CURLcode curl_easy_getinfo(CURL *curl, CURLINFO info, ...)
{
	const Api *a = api();
	if (a == nullptr)
		return CURLE_FAILED_INIT;
	va_list args;
	va_start(args, info);
	void *out = va_arg(args, void *);
	va_end(args);
	return a->easy_getinfo(curl, info, out);
}

const char *curl_easy_strerror(CURLcode code)
{
	const Api *a = api();
	return a != nullptr ? a->easy_strerror(code) : "libcurl.so.4 is missing";
}

}

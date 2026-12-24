#pragma once

#include <string>

#if __has_include(<eclipse.eclipse-menu/config.hpp>)
#include <eclipse.eclipse-menu/config.hpp>
#define XD_HAS_ECLIPSE_API 1
#elif __has_include(<eclipse.eclipse-menu/include/config.hpp>)
#include <eclipse.eclipse-menu/include/config.hpp>
#define XD_HAS_ECLIPSE_API 1
#endif

namespace xdeclipse {

template <class T>
void setInternal(std::string const& key, T const& value) {
#ifdef XD_HAS_ECLIPSE_API
    eclipse::config::setInternal(key, value);
#else
    (void)key;
    (void)value;
#endif
}

}

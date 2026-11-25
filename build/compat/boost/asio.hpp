#pragma once
// Compatibility stand-in, NOT Boost.Asio.
//
// archive_manager/includes/archive_manager.h has `#include <boost/asio.hpp>`, but nothing in
// archive_manager uses Boost.Asio. The tester does not vendor Boost, so this empty header
// satisfies that include. If upstream drops the include, delete this file.
// If archive_manager ever starts using Boost.Asio, this will fail to compile on purpose:
// add real Boost headers to include/ and remove this file.

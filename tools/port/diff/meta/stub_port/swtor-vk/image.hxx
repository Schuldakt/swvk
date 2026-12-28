// Stands in for the image: writes the views that are created to the trace.
#pragma once
#include <core/config>
#include <rc/rc.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/memory.hxx>
#include "trace.inc"
DAKTLIB_BEGIN_NAMESPACE_SWVK
#define IMAGE SwvkImage
#define VIEW SwvkImageView
#define KEY SwvkImageViewKey
#include "image.inc"
DAKTLIB_END_NAMESPACE_SWVK

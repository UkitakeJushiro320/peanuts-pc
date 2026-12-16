#pragma once
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER _WIN32_WINNT
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000007 /* NTDDI_WIN10_19H1 */
#endif
#if _WIN32_WINNT != 0x0A00 || WINVER != 0x0A00 || NTDDI_VERSION != 0x0A000007
#error Inconsistent Windows SDK target
#endif
#include <winsock2.h>
#include <windows.h>
#endif

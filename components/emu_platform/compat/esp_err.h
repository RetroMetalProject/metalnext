// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
// Stand-in for ESP-IDF's esp_err.h: the names the machines' glue (from the ESP32 version) uses
#ifndef RM_COMPAT_ESP_ERR_H
#define RM_COMPAT_ESP_ERR_H
typedef int esp_err_t;
#define ESP_OK			0
#define ESP_FAIL		-1
#define ESP_ERR_NO_MEM		0x101
#define ESP_ERR_INVALID_ARG	0x102
#define ESP_ERR_INVALID_STATE	0x103
#define ESP_ERR_INVALID_SIZE	0x104
#define ESP_ERR_NOT_FOUND	0x105
#define ESP_ERR_NOT_SUPPORTED	0x106	/* ESP-IDF's value; RaspMetal: load_path's "not mine" */
#endif

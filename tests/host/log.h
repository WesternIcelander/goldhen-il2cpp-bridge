#pragma once
#include <stdio.h>
#define LOG(fmt, ...) printf("[TEST] " fmt "\n", ##__VA_ARGS__)

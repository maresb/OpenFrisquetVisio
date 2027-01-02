#pragma once
#include <Arduino.h>
#include <vector>

extern uint32_t tempsMs;
extern unsigned rearmsRx;
extern std::vector<std::vector<byte>> emissions;
extern std::vector<uint32_t> emissionsMs;
extern std::vector<byte> reception;
extern std::vector<String> journal;

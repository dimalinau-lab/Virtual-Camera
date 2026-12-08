#pragma once

#include <string>

std::wstring findAdbExecutable();
bool sendAdbSocketCommand(const std::string& cmd, std::string* outPayload = nullptr);
bool hasAttachedAdbUsbDevice();
bool setupAdbForwards();
void startUsbAutoConnectWorker();

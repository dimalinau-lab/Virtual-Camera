#pragma once

#include <string>

std::wstring findAdbExecutable();
bool sendAdbSocketCommand(const std::string& cmd);
bool setupAdbForwards();
void startUsbAutoConnectWorker();

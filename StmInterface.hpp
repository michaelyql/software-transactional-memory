// This file contains declarations for the main StmInterface class. You will
// need to add declarations to this file as you develop your StmInterface.

#ifndef STMINTERFACE_HPP
#define STMINTERFACE_HPP

#include <chrono>

#include "IO.hpp"

class StmInterface
{
public:
	explicit StmInterface() {}

	void Accept(ClientConnection conn);

private:
	void ConnectionThread(ClientConnection conn);
};

inline std::chrono::microseconds::rep GetCurrentTimestamp() noexcept
{
	return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

#endif

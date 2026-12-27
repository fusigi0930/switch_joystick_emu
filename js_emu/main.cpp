#include <vector>
#include <map>
#include <iostream>
#include <thread>
#include <chrono>
#include <mutex>

#include <sys/socket.h>
#include <sys/syslog.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <unistd.h>

#include "js.h"
#include "clua.h"
#include "cmd.h"
#include "argparse.hpp"
#include "debug.h"
#include "net_broadcast.h"

#define JS_DEV "/dev/hidg0"

enum ESTATUS {
	STATUS_NORMAL = 0,
	STATUS_RUNNING,
};

CJoyStick *g_js = nullptr;
CNetBC *g_netbc = nullptr;

int g_nPort = 0;
int g_sock = -1;
int g_pc_xfer_sock = -1;
int g_nDisConn = 0;

std::thread *g_serverThread = nullptr;
std::thread *g_runThread = nullptr;
std::thread *g_pcXferThread = nullptr;
std::mutex g_runMutex;
CLua *g_pLua = nullptr;
CCommand *g_pCmd = nullptr;
int g_status = STATUS_NORMAL;

#define RELEASEMEM(e) \
	{ \
		if (nullptr != e) { \
			delete e; \
			e = nullptr; \
		} \
	}

static void cmdRun() {
	if (STATUS_RUNNING == g_status) {
		std::cout << "still running script file" << std::endl;
		return;
	}

	if (nullptr != g_runThread) {
		g_runThread->detach();
		RELEASEMEM(g_runThread);
	}

	g_status = STATUS_RUNNING;
	g_runThread = new std::thread([]()->void{
		RELEASEMEM(g_pLua);

		g_pLua = new CLua();
		g_pLua->setJoyStick(g_js);

		std::string szFile = g_pCmd->getAppendParam(PARAM_CMD);
		DMSG("run file: %s\n", szFile.c_str());
		g_pLua->runFile(szFile);

		std::cout << "run file finished" << std::endl;

		g_pLua->close();
		RELEASEMEM(g_pLua);
		g_status = STATUS_NORMAL;
		g_runMutex.unlock();
	});
}

static void cmdStop() {
	if (nullptr != g_pLua) {
		std::cout << "send stop event" << std::endl;
		g_pLua->stop();
	}
}

static void cmdAction() {
	CLua lua;
	lua.setJoyStick(g_js);
	std::string szCmd = g_pCmd->getAppendParam(PARAM_CMD);
	DMSG("run action: %s\n", szCmd.c_str());
	lua.runString(szCmd.c_str());
}

static void start_server() {
	g_sock = socket(AF_INET, SOCK_STREAM, 0);
	if (-1 == g_sock) return;

	sockaddr_in in = {0};
	in.sin_family = PF_INET;
	in.sin_addr.s_addr = INADDR_ANY;
	in.sin_port = htons(g_nPort);
	::bind(g_sock, reinterpret_cast<sockaddr*>(&in), sizeof(in));
	::listen(g_sock, 5);
	std::cout << "starting listen command..." << std::endl;
	g_pCmd = new CCommand();
	g_serverThread = new std::thread([]()->void{
		// fetch command from network
		sockaddr_in client = {0};
		while (-1 != g_sock) {
			unsigned int leng = sizeof(client);
			int client_fd = ::accept(g_sock, reinterpret_cast<sockaddr*>(&client), &leng);

			while (0 == g_nDisConn) {
				char szBuf[1024] = {0};
				ssize_t ret = ::recv(client_fd, szBuf, sizeof(szBuf) -1, 0);
				if (0 >= ret) {
					break;
				}

				g_pCmd->clearStream();
				g_pCmd->command(szBuf);
				switch (g_pCmd->getParam(PARAM_CMD)) {
					default: break;
					case VALUE_RUN: g_runMutex.lock(); cmdRun(); break;
					case VALUE_STOP: cmdStop(); break;
					case VALUE_DISCONNECT: g_nDisConn = 1; break;
					case VALUE_ACTION: cmdAction(); break;
					case VALUE_QUIT:
						if (nullptr != g_pLua) {
							g_pLua->stop();
							g_runMutex.lock();
						}
						::close(client_fd);
						::close(g_sock);
						g_sock = -1;
						return;
				}
			}
			::close(client_fd);
		}
	});
}

static void startPcXferServer() {
	g_pc_xfer_sock = socket(AF_INET, SOCK_STREAM, 0);
	if (-1 == g_pc_xfer_sock) return;

	sockaddr_in in = {0};
	in.sin_family = PF_INET;
	in.sin_addr.s_addr = INADDR_ANY;
	in.sin_port = htons(QT_APP_TRANS_PORT);
	::bind(g_pc_xfer_sock, reinterpret_cast<sockaddr*>(&in), sizeof(in));
	::listen(g_pc_xfer_sock, 1);
	std::cout << "starting listen xfer data..." << std::endl;

	g_pcXferThread = new std::thread([]()->void{
		// fetch command from network
		sockaddr_in client = {0};
		while (-1 != g_pc_xfer_sock) {
			unsigned int leng = sizeof(client);
			int client_fd = ::accept(g_pc_xfer_sock, reinterpret_cast<sockaddr*>(&client), &leng);

			while (0 == g_nDisConn) {
				char szBuf[20] = {0};
				ssize_t ret = ::recv(client_fd, szBuf, sizeof(szBuf), 0);
				if (0 >= ret) {
					break;
				}

				// xfer data to switch~
				if (nullptr != g_js) {
					g_js->xferData(szBuf, REPORT_LENG);
				}
			}
			::close(client_fd);
		}
	});
}

static void sendCmd(std::string szServer, std::string szCmd) {
		// seperate the ip address and port
		size_t p = szServer.find(':');
		if (std::string::npos == p) {
			std::cerr << "invalid ip address and port format" << std::endl;
			
			return;
		}

		std::string ip = szServer.substr(0, p);
		int nPort = std::stoi(szServer.substr(p+1));
		std::cout << "sending command to ip: " << ip << ", port: " << nPort << " ..." << std::endl;

		sockaddr_in in = {0};
		in.sin_family = AF_INET;
		in.sin_port = htons(nPort);
		in.sin_addr.s_addr = inet_addr(ip.c_str());

		int sock = socket(AF_INET, SOCK_STREAM, 0);
		if (0 > sock) {
			std::cerr << "create network socket failed" << std::endl;
			return;
		}

		if (0 > connect(sock, reinterpret_cast<sockaddr*>(&in), sizeof(in))) {
			std::cerr << "connect failed" << std::endl;
			close(sock);
			return;
		}

		// send command
		send(sock, szCmd.c_str(), szCmd.length(), 0);
		close(sock);
}


int main(int argc, char* argv[]) {

	argparse::ArgumentParser args("js_emu");
	auto &mode = args.add_mutually_exclusive_group(true);
	mode.add_argument("-s", "--server").help("create a network service for receiving command from the remote computer or tools").scan<'i', int>();
	mode.add_argument("-t", "--test").help("run the test command for the joy sticket gadget");
	args.add_group("client command options");
	args.add_argument("-c", "--cmd").help("send the js command to the server");
	mode.add_argument("--ip").help("the server ip address and port number");

	try {
		args.parse_args(argc, argv);
	} catch(const std::runtime_error &err) {
		std::cerr << err.what() << std::endl;
		std::cerr << args;
		return 1;
	}

	bool bServer = false;
	std::string szCmd, szTest, szIp;
	if (args.is_used("--server")) {
		g_nPort = args.get<int>("--server");
		bServer = true;
	}
	if (args.is_used("--test")) {
		szTest = args.get<std::string>("--test");
	}
	if (args.is_used("--ip")) {
		szIp = args.get<std::string>("--ip");
	}
	if (args.is_used("--cmd")) {
		szCmd = args.get<std::string>("--cmd");
	}
	if (!szIp.empty() && !szCmd.empty()) {
		std::cout << "send command to the joy emu server..." << std::endl;
		sendCmd(szIp, szCmd);
		return 0;
	}
	else if ((!szIp.empty() && szCmd.empty()) || (szIp.empty() && !szCmd.empty())) {
		std::cerr << "lost ip address or command..." << std::endl;
		return 0;
	}

	if (bServer) {
		g_netbc = new CNetBC(g_nPort);
		g_netbc->start();
		g_netbc->enable(true);
		g_js = new CJoyStick(JS_DEV);
		if (nullptr == g_js) {
			std::cout << "allocate joystick control memory failed" << std::endl;
			return -1;
		}
		g_js->init();
		g_js->resetJoyStick();
		g_js->resetData();

		std::cout << "starting jsemu server on port: " << g_nPort << " ...." << std::endl;

		startPcXferServer();
		start_server();
		if (nullptr != g_serverThread) {
			g_serverThread->join();
		}

		if (nullptr != g_pcXferThread) {
			g_pcXferThread->join();
		}

		if (-1 != g_sock) {
			::close(g_sock);
			g_sock = -1;
		}

		if (-1 != g_pc_xfer_sock) {
			::close(g_pc_xfer_sock);
			g_pc_xfer_sock = -1;
		}

		if (nullptr != g_runThread) g_runThread->detach();
		RELEASEMEM(g_runThread);
		RELEASEMEM(g_serverThread);
		RELEASEMEM(g_pcXferThread);
		RELEASEMEM(g_pCmd);
		RELEASEMEM(g_pLua);
		g_js->close();
		RELEASEMEM(g_js);
		RELEASEMEM(g_netbc);
	}
	else {
		g_js = new CJoyStick(JS_DEV);
		if (!szTest.empty()) {
			if (nullptr == g_js) {
				std::cout << "allocate joystick control memory failed" << std::endl;
				return -1;
			}
			if (g_js->init()) {
				g_js->resetJoyStick();
				g_js->resetData();

				CLua lua;
				lua.setJoyStick(g_js);
				lua.runString(szTest);			
			}
		}
		if (!szCmd.empty() && !szIp.empty()) {
			std::cout << "sending command to joystick server..." << std::endl;
			sendCmd(szIp, szCmd);
		}
		g_js->close();
		RELEASEMEM(g_js);
	}



	return 0;
}
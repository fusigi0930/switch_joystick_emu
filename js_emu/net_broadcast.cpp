#include "net_broadcast.h"

#include <iostream>

#include <arpa/inet.h>
#include <fstream>
#include <ifaddrs.h>
#include <iostream>
#include <net/if.h>
#include <netinet/in.h>

#include <avahi-common/alternative.h>
#include <avahi-common/error.h>
#include <avahi-common/malloc.h>

#define BC_NAME "hidbc_service"
#define BC_TYPE "_hidbc._tcp"
#define BC_IFACE "wlan0"

static std::string getIp(std::string iface) {
	struct ifaddrs *ifaddr = nullptr;
	if (-1 == ::getifaddrs(&ifaddr)) {
		std::cerr << "get interface: " << iface << " failed" << std::endl;
		return "";
	}

	std::string ip;
	for (struct ifaddrs *ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
		if (!ifa->ifa_addr || !ifa->ifa_name) continue;
		if (ifa->ifa_addr->sa_family == AF_INET && iface == ifa->ifa_name) {
			char buf[INET_ADDRSTRLEN] = {0};
			auto *sin = reinterpret_cast<struct sockaddr_in *>(ifa->ifa_addr);
			if (::inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
				ip = buf;
				break;
			}
		}
	}

	::freeifaddrs(ifaddr);
	return ip;
}

static std::string getUsbGadgetConfig() {
	std::ifstream config("/sys/kernel/config/usb_gadget/switch_pro/configs/c.1/strings/0x409/configuration");
	if (!config) {
		std::cerr << "read usb gadget failed" << std::endl;
		return "";
	}

	std::string line;
	std::getline(config, line);
	while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
		line.pop_back();
	}
	return line;
}


CNetBC::CNetBC() {
	m_poll = nullptr;
	m_client = nullptr;
	m_group = nullptr;
	m_bBroadcast = false;
	m_nPort = -1;
}

CNetBC::CNetBC(int port) : m_nPort(port) {
	m_poll = nullptr;
	m_client = nullptr;
	m_group = nullptr;
	m_bBroadcast = false;
}

CNetBC::~CNetBC() {
	stop();
}

bool CNetBC::start() {
	m_name = BC_NAME;
	m_type = BC_TYPE;
	m_poll = avahi_threaded_poll_new();

	if (m_name.empty() || !m_poll) {
		stop();
		std::cerr << "initial avahi poll failed" << std::endl;
		return false;
	}

	int err = 0;
	m_client = avahi_client_new(
		avahi_threaded_poll_get(m_poll),
		AVAHI_CLIENT_NO_FAIL,
		CNetBC::clientCallback,
		this,
		&err
	);
	if (!m_client) {
		stop();
		std::cerr << "initial avahi client failed" << std::endl;
		return false;		
	}

	if (0 > avahi_threaded_poll_start(m_poll)) {
		std::cerr << "initial avahi start failed" << std::endl;
		stop();
		return false;
	}

	return true;
}

void CNetBC::stop() {
	if (m_poll) {
		avahi_threaded_poll_stop(m_poll);
	}
	if (m_client) {
		avahi_client_free(m_client);
		m_client = nullptr;
		m_group = nullptr;
	}
	if (m_poll) {
		avahi_threaded_poll_free(m_poll);
		m_poll = nullptr;
	}
	m_bBroadcast = false;
}

void CNetBC::enable(bool enable) {
	if (!m_poll || !m_client) return;

	avahi_threaded_poll_lock(m_poll);
	m_bBroadcast = enable;
	if (AVAHI_CLIENT_S_RUNNING == avahi_client_get_state(m_client)) {
		if (m_bBroadcast) {
			publishLocked(m_client);
		} else {
			unpublishLocked();
		}		
	}
	avahi_threaded_poll_unlock(m_poll);
}

void CNetBC::clientCallback(AvahiClient *c, AvahiClientState state, void *userdata) {
	auto *p = static_cast<CNetBC *>(userdata);
	if (!p) {
		std::cerr << __PRETTY_FUNCTION__ << " get userdata failed" << std::endl;
		return;		
	}

	switch(state) {
		case AVAHI_CLIENT_S_RUNNING:
			if (p->m_bBroadcast) {
				p->publishLocked(c);
			}
			break;

		case AVAHI_CLIENT_S_COLLISION:
		case AVAHI_CLIENT_S_REGISTERING:
			p->unpublishLocked();
			break;

		case AVAHI_CLIENT_FAILURE:
			std::cerr << "avahi client failure: "
					  << avahi_strerror(avahi_client_errno(c)) << std::endl;
			break;

		default:
			break;
	}
}

void CNetBC::groupCallback(AvahiEntryGroup *g, AvahiEntryGroupState state, void *userdata) {
	auto *p = static_cast<CNetBC *>(userdata);
	if (!p) {
		std::cerr << __PRETTY_FUNCTION__ << " get userdata failed" << std::endl;
		return;
	}
	if (!p->m_group) {
		p->m_group = g;
	}

	switch(state) {
		case AVAHI_ENTRY_GROUP_ESTABLISHED: {
			std::cout << "avahi broadcast on: " << p->m_name
			          << " (" << p->m_type << " on " << BC_IFACE << ")" << std::endl;
		} break;
		case AVAHI_ENTRY_GROUP_COLLISION: {
			char *alt = avahi_alternative_service_name(p->m_name.c_str());
			if (!alt) break;
			p->m_name = alt;
			avahi_entry_group_reset(g);
			if (p->m_bBroadcast) {
				p->publishLocked(avahi_entry_group_get_client(g));
			}
		} break;
		case AVAHI_ENTRY_GROUP_FAILURE:
			std::cerr << "avahi entry group failure: "
		          << avahi_strerror(avahi_client_errno(avahi_entry_group_get_client(g)))
		          << std::endl;
			break;
		default:
			break;
	}
}

void CNetBC::publishLocked(AvahiClient *c) {
	if (!m_bBroadcast || !c) {
		std::cout << "broadcast is not enbaled" << std::endl;
		return;
	}
	if (!m_group) {
	m_group = avahi_entry_group_new(c, &CNetBC::groupCallback, this);
		if (!m_group) {
			std::cerr << "avahi entry_group_new failed: "
			          << avahi_strerror(avahi_client_errno(c)) << std::endl;
			return;
		}
	}

	if (!avahi_entry_group_is_empty(m_group)) {
		std::cerr << "group is empyt" << std::endl;
		return;
	}

	unsigned int rawIdx = ::if_nametoindex(BC_IFACE);
	if (rawIdx == 0) {
		std::cerr << "network interface not found: " BC_IFACE << std::endl;
		return;
	}
	AvahiIfIndex ifIdx = static_cast<AvahiIfIndex>(rawIdx);
	std::string szIp = getIp(BC_IFACE);
	std::string ug = getUsbGadgetConfig();

	std::cout << "add service: " << m_name.c_str() << ", type: " << m_type.c_str() << std::endl;

	for (int attempt = 0; attempt < 16; attempt++) {
		int ret = avahi_entry_group_add_service(
			m_group,
			ifIdx,
			AVAHI_PROTO_INET,
			static_cast<AvahiPublishFlags>(0),
			m_name.c_str(),
			m_type.c_str(),
			nullptr,
			nullptr,
			m_nPort,
			szIp.c_str(),
			ug.c_str(),
			static_cast<const char *>(nullptr)
		);
		if (ret == AVAHI_ERR_COLLISION) {
			char *alt = avahi_alternative_service_name(m_name.c_str());
			if (!alt) return;
			m_name = alt;
			avahi_entry_group_reset(m_group);
			continue;
		}
		if (0 > ret) {
			std::cerr << "avahi add_service failed: " << avahi_strerror(ret) << std::endl;
			return;
		}

		ret = avahi_entry_group_commit(m_group);
		if (0 > ret) {
			std::cerr << "avahi commit failed: " << avahi_strerror(ret) << std::endl;
		}
		
		return;
	}
}

void CNetBC::unpublishLocked() {
	if (m_group && !avahi_entry_group_is_empty(m_group)) {
		avahi_entry_group_reset(m_group);
		std::cout << "avahi broadcast OFF (client connected)" << std::endl;
	}
}

void CNetBC::setPort(int port) {
	m_nPort = port;
}

int CNetBC::getUGMode() {
	std::string ug = getUsbGadgetConfig();
	if (0 == ug.compare("Switch Pro Config (combo)")) {
		return (_UGHID_MODE_JS | _UGHID_MODE_KB | _UGHID_MODE_MS);
	}
	else if (0 == ug.compare("Switch Pro Config (switch)")) {
		return _UGHID_MODE_JS;
	}
	else if (0 == (0 == ug.compare("Switch Pro Config (km)"))) {
		return (_UGHID_MODE_KB | _UGHID_MODE_MS);
	}
	return 0;
}
#ifndef __NET_BROADCAST_H__
#define __NET_BROADCAST_H__

#include <string>

#include <avahi-client/client.h>
#include <avahi-client/publish.h>
#include <avahi-common/thread-watch.h>

#define _UGHID_MODE_JS		(0x01)
#define _UGHID_MODE_KB		(0x01 << 1)
#define _UGHID_MODE_MS		(0x01 << 2)

class CNetBC {
private:
	AvahiThreadedPoll *m_poll;
	AvahiClient *m_client;
	AvahiEntryGroup *m_group;

	std::string m_name;
	std::string m_type;

	bool m_bBroadcast;
	int m_nPort;
public:
	CNetBC();
	CNetBC(int port);
	virtual ~CNetBC();

	bool start();
	void stop();
	void enable(bool enable);
	void setPort(int port);
	int getUGMode();

private:
	static void clientCallback(AvahiClient *c, AvahiClientState state, void *userdata);
	static void groupCallback(AvahiEntryGroup *g, AvahiEntryGroupState state, void *userdata);

	void publishLocked(AvahiClient *c);
	void unpublishLocked();
};

#endif
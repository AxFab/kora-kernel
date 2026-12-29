# DNS testing
# Scenari: a client looks for some domains, on the server given by DHCP
ERROR ON

NODE gateway 1
IP4_CONFIG gateway:eth:1 "dhcp-server dns=192.168.0.1"
LINK lan gateway:eth:1
SOCKET gateway @dns udp
BIND @dns 0.0.0.0:53
DNSD @dns www.kora.org 10.20.30.40

NODE alice 1
RESOLVE alice www.kora.org none
LINK lan alice:eth:1
ADDRESS alice:eth:1 192.168.0.4

RESOLVE alice www.kora.org 10.20.30.40
RESOLVE alice www.kora.org. 10.20.30.40
RESOLVE alice kora.org none
RESOLVE alice www..org none
RESOLVE alice 1.2.3.4 1.2.3.4

# A request is lost
LOSE 1
RESOLVE alice www.kora.org 10.20.30.40

CLOSE @dns
TEMPO
UNLINK lan gateway:eth:1
UNLINK lan alice:eth:1
KILL alice
KILL gateway
QUIT

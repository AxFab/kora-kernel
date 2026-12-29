# Malformed packets
# Scenari: packets of all protocols are damaged, then the network must still work
ERROR ON

NODE gateway 1
IP4_CONFIG gateway:eth:1 "dhcp-server dns=192.168.0.1"
LINK lan gateway:eth:1
SOCKET gateway @dns udp
BIND @dns 0.0.0.0:53
DNSD @dns www.kora.org 10.20.30.40
NODE alice 1
LINK lan alice:eth:1
ADDRESS alice:eth:1 192.168.0.4

PING alice 192.168.0.1 64
RESOLVE alice www.kora.org 10.20.30.40
FUZZ lan 2000 1
FUZZ lan 2000 2
WAIT 1000

# The damaged packets might have changed the addresses: start again
UNLINK lan alice:eth:1
UNLINK lan gateway:eth:1
WAIT 1000
LINK lan gateway:eth:1
LINK lan alice:eth:1
ADDRESS alice:eth:1 192.168.0.4
RESOLVE alice www.kora.org 10.20.30.40
PING alice 192.168.0.1 64

CLOSE @dns
TEMPO
UNLINK lan gateway:eth:1
UNLINK lan alice:eth:1
KILL alice
KILL gateway
QUIT

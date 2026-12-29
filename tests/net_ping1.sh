# Ping testing
# Scenari: payloads of all kinds, loopback and nobody to respond
ERROR ON

NODE alice 1
IP4_CONFIG alice:eth:1 ip=192.168.0.1
LINK lan alice:eth:1
NODE bob 1
IP4_CONFIG bob:eth:1 ip=192.168.0.2
LINK lan bob:eth:1
TEMPO

PING alice 192.168.0.2 1
PING alice 192.168.0.2 5
PING bob 192.168.0.1 63
PING bob 192.168.0.1 64
PING alice 127.0.0.1 7
PING alice 192.168.0.1 9
NOPING alice 192.168.0.3 4
NOPING alice 8.8.8.8 4

UNLINK lan alice:eth:1
UNLINK lan bob:eth:1
KILL alice
KILL bob
QUIT

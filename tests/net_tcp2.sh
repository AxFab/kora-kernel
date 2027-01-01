# Malformed TCP packets
# Scenari: packets of some connections are damaged, then TCP must still work
ERROR ON

NODE alice 1
IP4_CONFIG alice:eth:1 "ip=192.168.0.1 mask=255.255.255.0"
LINK lan alice:eth:1
NODE bob 1
IP4_CONFIG bob:eth:1 "ip=192.168.0.2 mask=255.255.255.0"
LINK lan bob:eth:1
TEMPO

SOCKET alice @srv tcp
BIND @srv 0.0.0.0:80
LISTEN @srv 5
DATA @d 700

# One which talks, another which starts, and damaged copies of their packets
SOCKET bob @s tcp
CONNECT @s 192.168.0.1:80
ACCEPT @srv @c 2000
SEND @s @d
SEND @c @d
SOCKET bob @s2 tcp
CONNECT @s2 192.168.0.1:80
SEND @s2 @d
FUZZ lan 3000 1
CLOSE @s
CLOSE @c
FUZZ lan 3000 2
CLOSE @s2
CLOSE @srv
WAIT 1000

# The hardware addresses might be wrong: start again
UNLINK lan alice:eth:1
UNLINK lan bob:eth:1
WAIT 500
LINK lan alice:eth:1
LINK lan bob:eth:1
TEMPO
SOCKET alice @srv tcp
BIND @srv 0.0.0.0:81
LISTEN @srv 5
SOCKET bob @s tcp
CONNECT @s 192.168.0.1:81
ACCEPT @srv @c 2000
TRANSFER @s @c 50000
CLOSE @s
FINISHED @c
CLOSE @c
CLOSE @srv
RMBUF @d
UNLINK lan alice:eth:1
UNLINK lan bob:eth:1
KILL alice
KILL bob
QUIT

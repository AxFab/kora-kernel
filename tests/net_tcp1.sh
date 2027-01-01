# TCP on a bad network
# Scenari: packets are lost or late, all the data must be there and in order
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

# The first ones of the handshake: SYN, then SYN+ACK
SOCKET bob @s tcp
LOSE 1
CONNECT @s 192.168.0.1:80
ACCEPT @srv @c 2000
DATA @d 100
DATA @r 1
LOSE 1
SEND @s @d
RECV @c @r
EXPECT EQ @d @r

TRANSFER @s @c 500000
# Only late packets
NOISE 0 20
TRANSFER @s @c 300000
NOISE 2 0
TRANSFER @s @c 100000
NOISE 3 10
TRANSFER @s @c 60000

# The end might be lost too
SEND @s @d
CLOSE @s
RECV @c @r
EXPECT EQ @d @r
FINISHED @c
CLOSE @c
CONNECTIONS alice 0
NOISE 0 0

# Nobody answers anymore
SOCKET bob @s tcp
CONNECT @s 192.168.0.1:80
ACCEPT @srv @c 2000
SOCKET bob @t tcp
LOSE 1000
CONNECT_KO @t 192.168.0.1:80 ETIMEDOUT
LOSE 0
SEND @s @d
RECV @c @r
EXPECT EQ @d @r

CLOSE @c
CLOSE @s
CLOSE @t
CLOSE @srv
RMBUF @d
RMBUF @r
UNLINK lan alice:eth:1
UNLINK lan bob:eth:1
KILL alice
KILL bob
QUIT

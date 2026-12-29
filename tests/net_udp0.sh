# Udp simple exchange testing
# Scenari: I CONNECT to a UDP service and excahnge some packets
ERROR ON

NODE server 1
IP4_CONFIG server:eth:1 ip=192.168.0.1
LINK lan server:eth:1

NODE alice 1
IP4_CONFIG alice:eth:1 ip=192.168.0.4
LINK lan alice:eth:1
TEMPO

SOCKET server @sks udp
BIND @sks 0.0.0.0:7003
# Nobody is there yet
ACCEPT @sks @sk0 0

SOCKET alice @ska udp
CONNECT @ska 192.168.0.1:7003

TEXT @ba "Hello, I'm Alice\n"
SEND @ska @ba
TEMPO

ACCEPT @sks @sk0 50
EXPECT NONULL @sk0
RECV @sk0 @bs
EXPECT EQ @ba @bs
TEXT @bs "Hello Alice\n"
SEND @sk0 @bs

RECV @ska @ba
EXPECT EQ @ba @bs

# Create a second client

NODE bob 1
IP4_CONFIG bob:eth:1 ip=192.168.0.5
LINK lan bob:eth:1
TEMPO

SOCKET bob @skb udp
CONNECT @skb 192.168.0.1:7003

TEXT @bb "Hello, I'm Bob\n"
SEND @skb @bb
TEMPO

ACCEPT @sks @sk1 500
EXPECT NONULL @sk1
RECV @sk1 @bs
EXPECT EQ @bb @bs

TEXT @bs "Hello Bob\n"
SEND @sk1 @bs
RECV @skb @bb
EXPECT EQ @bb @bs

# The other messages of a known client go to its own socket
TEXT @ba "Nice to meet you!\n"
SEND @ska @ba
RECV @sk0 @bs
EXPECT EQ @ba @bs
ACCEPT @sks @sk2 50
EXPECT NULL @sk2

TEXT @bs "See you Bob\n"
SEND @sk1 @bs
RECV @skb @bb
EXPECT EQ @bb @bs

# Cleaning
CLOSE @sk0
CLOSE @sk1
CLOSE @sks
CLOSE @ska
CLOSE @skb

UNLINK lan server:eth:1
UNLINK lan alice:eth:1
UNLINK lan bob:eth:1
KILL server
KILL alice
KILL bob

RMBUF @ba
RMBUF @bb
RMBUF @bs

QUIT

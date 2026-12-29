# DHCP testing
# Scenari: a server gives addresses, some packets are lost and leases are renewed
ERROR ON

NODE gateway 1
IP4_CONFIG gateway:eth:1 "ip=10.0.7.1 mask=255.255.255.0 dhcp-server dns=10.0.7.1 lease=4"
LINK lan gateway:eth:1
TEMPO

NODE alice 1
LINK lan alice:eth:1
ADDRESS alice:eth:1 10.0.7.4

# The first messages are lost
NODE bob 1
LOSE 1
LINK lan bob:eth:1
ADDRESS bob:eth:1 10.0.7.5

PING alice 10.0.7.5 11
PING bob 10.0.7.4 12

# The same client keeps its address
UNLINK lan alice:eth:1
LINK lan alice:eth:1
TEMPO
ADDRESS alice:eth:1 10.0.7.4

# The leases are renewed before they end
WAIT 5000
ADDRESS alice:eth:1 10.0.7.4
ADDRESS bob:eth:1 10.0.7.5
PING alice 10.0.7.5 13

# Without server, the address is lost
UNLINK lan gateway:eth:1
WAIT 1000
ADDRESS bob:eth:1 none
NODE carol 1
LINK lan carol:eth:1

# and we get it when there is a server again
LINK lan gateway:eth:1
ADDRESS bob:eth:1 10.0.7.5
ADDRESS alice:eth:1 10.0.7.4
ADDRESS carol:eth:1 10.0.7.6
PING carol 10.0.7.1 14

UNLINK lan gateway:eth:1
UNLINK lan alice:eth:1
UNLINK lan bob:eth:1
UNLINK lan carol:eth:1
KILL alice
KILL bob
KILL carol
KILL gateway
QUIT

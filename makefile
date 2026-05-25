CC:=gcc

sender: sender.c
	-$(CC) -o $@ $^ 


modbus_master: modbus_master.c
	-$(CC) -o $@ $^ -lmodbus

modbus_slave: modbus_slave.c
	-$(CC) -o $@ $^ -lmodbus



tcp_server: tcp_server.c
	-$(CC) -o $@ $^

modbus_gateway: modbus_gateway.c
	-$(CC) -o $@ $^ -lmodbus -lpthread -lcjson -lmosquitto

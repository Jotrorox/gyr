delete
break http.mt:32
run
bt 2
mote-str req.path
print conn
whatis conn
mote-fd conn.fd
info locals
kill

delete
break http.gyr:32
run
bt 2
gyr-str req.path
print conn
whatis conn
gyr-fd conn.fd
info locals
kill

;; Function results cannot retain a call-scoped borrow, even if the
;; selected result case would not contain it.
(component
  (type $item (resource (rep i32)))
  (core module $m
    (func (export "bad") (result (ref extern)) unreachable))
  (core instance $i (instantiate $m))
  (func (export "bad") (result (option (borrow $item))) (canon lift (core func $i "bad") gc)))

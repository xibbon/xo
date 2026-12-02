extends RefCounted

var calls := 0


func before_each() -> void:
	calls += 1


func test_double() -> bool:
	return Calc.double(2) == 4


func test_fails() -> bool:
	return false


func test_message():
	return "expected 5, got 4"


func test_error() -> void:
	push_error("boom from test")


func test_await() -> bool:
	await Engine.get_main_loop().process_frame
	return calls > 0


func test_slow():
	await Engine.get_main_loop().create_timer(5.0).timeout
	return true

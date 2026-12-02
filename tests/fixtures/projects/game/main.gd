extends Node2D

var frames := 0
var jumps := 0
var started := false


func _ready() -> void:
	print("game ready")
	$StartButton.pressed.connect(_on_start_pressed)


func _process(_delta: float) -> void:
	frames += 1
	if Input.is_action_just_pressed("jump"):
		jumps += 1
		print("jump ", jumps)


func _on_start_pressed() -> void:
	started = true
	$Score.text = "started"
	print("start pressed")


func add(a: int, b: int) -> int:
	var total := a + b
	return total

class_name Enemy
extends CharacterBody2D

signal died(by: Node)

const MAX_HEALTH = 5

var health: int = 3


func hit(amount: int = 1) -> void:
	health -= amount

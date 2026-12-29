# Remove wrong libob.a library dependency when using cpp files
list(REMOVE_ITEM CMAKE_C_IMPLICIT_LINK_LIBRARIES ob)

add_stm32_executable(reg_led
    SOURCES reg_led.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(hal_led
    SOURCES hal_led.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(key_led
    SOURCES key_led.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(uart_echo
    SOURCES uart_echo.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(dbg_demo
    SOURCES dbg_demo.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(oled_demo
    SOURCES oled_demo.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(mpu6050_demo
    SOURCES mpu6050_demo.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(exti_demo
    SOURCES exti/exti_demo.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(through_beam_infrared_sensor
    SOURCES exti/through_beam_infrared_sensor.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(exti_rotaty_encoder
    SOURCES exti/exti_rotaty_encoder.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(tim_demo
    SOURCES tim/tim_demo.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(tim_etrf
    SOURCES tim/tim_etrf.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(tim_pwm_demo
    SOURCES tim/tim_pwm_demo.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(tim_pwm_led
    SOURCES tim/tim_pwm_led.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(tim_pwm_servo
    SOURCES tim/tim_pwm_servo.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(tim_pwm_tb6612
    SOURCES tim/tim_pwm_tb6612.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(tim_ic_demo
    SOURCES tim/tim_ic_demo.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(tim_pwmi_demo
    SOURCES tim/tim_pwmi_demo.cpp
    LINK_LIBS stm32_common
)

add_stm32_executable(tim_encoder_demo
    SOURCES tim/tim_encoder_demo.cpp
    LINK_LIBS stm32_common
)

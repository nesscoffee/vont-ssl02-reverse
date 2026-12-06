import esphome.codegen as cg
from esphome.components import light, uart

DEPENDENCIES = ["uart"]

vont_ns = cg.esphome_ns.namespace("vont")
VontLightOutput = vont_ns.class_("VontLightOutput", light.LightOutput, uart.UARTDevice)

CONFIG_SCHEMA = light.light_schema(
    VontLightOutput, type_=light.LightType.RGB
).extend(uart.UART_DEVICE_SCHEMA)


async def to_code(config):
    var = await light.new_light(config)
    await uart.register_uart_device(var, config)

# VL53L9 Example Code Applications

## ranging_csi (available only on STM32N6 platforms)

This application illustrates how to acquire raw ranging data from a single sensor over MIPI CSI-2 and process it.
Sensor control is achieved through I3C, while frame data is received through the platform's CSI camera pipeline.
A `vl53l9-transform-c` instance (postprocessing library) is configured to output processed depth.

For each received frame, the application:
- waits for the camera pipeline to signal that a complete frame is available
- parses the CSI frame and removes transport padding to extract the raw ranging data
- processes the raw data while the sensor acquires the next frame

Depth frames can optionally be displayed on a supported screen or printed to the console.

## ranging_i3c

This application illustrates how to acquire raw ranging data from a single sensor over MIPI I3C and process it.
Both sensor control and data transfer are achieved through I3C.
A `vl53l9-transform-c` instance (postprocessing library) is configured to output processed depth.

The application uses two raw data buffers to overlap frame transfer and processing. At each iteration, it:
- triggers a sensor acquisition and waits for the frame-ready interrupt
- starts an asynchronous I3C DMA transfer into the capture buffer
- processes the previous frame stored into the processing buffer
- waits for the transfer to complete and acknowledges the received frame
- swaps the capture and processing buffer indexes

Depth frames can optionally be displayed on a supported screen or printed to the console.

## ranging_multi_i3c

This application illustrates the procedure to collect and process data from multiple sensors.
A `vl53l9-transform-c` instance (postprocessing library) is created for each device since it relies on sensor's calibration data to process received frames.

Given a list of sensors, at each iteration the application:
- starts capturing the data coming from the current sensor in an asynchrnous way
- triggers the acquisition of the next sensor
- processes the data captured by the previous sensor

Depending on the value of the `CONF_SHARED_I3C_BUS` (see `vl53l9_app_conf.h`) this application can be used either to gather data from:
- one device per available I3C bus
- multiple devices on one shared I3C bus

In case of multiple devices on the same bus, the application executes an additional routine to power on the devices one by one, updating their static address and I3C PID (instance identifier) with unique values to avoid collisions on the bus before and after the dynamic address assignment.

This operation is not required if the devices don't share the same bus or if the static address or PID have been updated in the internal OTP memory during the assembly.

## Troubleshooting

In case of issue please check the following points:

- `NB_DEVICES` and the device descriptor in `vl53l9_device_conf[.h|.c]` are aligned with the hardware setup
- `PLATFORM_BUS_PROPERTY_I3C_LEGACY` flag is set for devices trying in case there's need to perform read/write operation before DAA.
- `PLATFORM_BUS_PROPERTY_I3C_LEGACY` flag is cleared after DAA
- `instance_id` is unique for each device before initiating DAA (otherwise it will end up in a collision)

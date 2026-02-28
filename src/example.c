/*****************************************************************************
 * Copyright (c) 2024 Renesas Electronics Corporation
 * All Rights Reserved.
 * 
 * This code is proprietary to Renesas, and is license pursuant to the terms and
 * conditions that may be accessed at:
 * https://www.renesas.com/eu/en/document/msc/renesas-software-license-terms-gas-sensor-software
 *****************************************************************************/

/**
 * @file    example.c
 * @brief   This is an example for the ZMOD4410 gas sensor using the iaq_2nd_gen library.
 * @version 4.2.0
 * @author  Renesas Electronics Corporation
 **/

#include "zmod4xxx.h"
#include "zmod4xxx_hal.h"
#include "zmod4xxx_cleaning.h"
#include "hsxxxx.h"
#include "zmod4410_config_iaq2.h"
#include "zmod4510_config_no2_o3.h"
#include "iaq_2nd_gen.h"

/* Generic gas sensor declarations */
static uint8_t zmod4xxx_status;

/* ZMOD4410 specific declarations */
static zmod4xxx_dev_t dev;
static uint8_t adc_result[ZMOD4410_ADC_DATA_LEN];
static uint8_t prod_data[ZMOD4410_PROD_DATA_LEN];

/* ZMOD4510 specific declarations */
static zmod4xxx_dev_t dev4510;
static uint8_t adc_result4510[ZMOD4510_ADC_DATA_LEN];
static uint8_t prod_data4510[ZMOD4510_PROD_DATA_LEN];
static zmod4xxx_dev_t* compSensor = NULL;  /* pointer will be set if ZMOD4510 is found */

/* IAQ_2nd_Gen specific declarations */
static iaq_2nd_gen_handle_t  algo_handle;
static iaq_2nd_gen_results_t algo_results;
static iaq_2nd_gen_inputs_t  algo_input;

/* Temperature and humidity sensor related declarations */
static HSxxxx_t          hsxxxx;
static HSxxxx_t*         htSensor = NULL;  /* pointer will be set if HSxxxx is found */
static HSxxxx_Results_t  htResults;

/* Other runtime variables */
static int              ret;
static Interface_t      hal;
static uint32_t         remainingLoopTime;
static uint8_t          loop_cnt = 0;
static char const*      errContext;

int  detect_and_configure(zmod4xxx_dev_t*, int, char const**);
void read_and_verify(zmod4xxx_dev_t*, uint8_t*, char const*);

int main() {
    /* ********************* HARDWARE SPECIFIC FUNCTION *********************
     *
     * HAL Initialization - provide implementations of I2C communication,
     * delay and other hardware specific functionality.
     * 
     * Porting the example to customer specific hardware requires provision 
     * of a custom HAL layer implementation. HAL_Init is part of this. 
     * Please refer to the Firmware documentation for further information.
     * 
     * All sensor API calls in this example will use the HAL implementation
     * to communicate with the sensor.  */
    ret = HAL_Init(&hal);
    if (ret) {
        HAL_HandleError(ret, "Hardware initialization");
    }

    printf("##### Setting up ZMOD4410 sensor #####\n");
    
    /* ZMOD4410 data structure initialization */
    dev.i2c_addr = ZMOD4410_I2C_ADDR;
    dev.pid = ZMOD4410_PID;
    dev.init_conf = &zmod_iaq2_sensor_cfg[INIT];
    dev.meas_conf = &zmod_iaq2_sensor_cfg[MEASUREMENT];
    dev.prod_data = prod_data;
    
    ret = detect_and_configure(&dev, ZMOD4410_PROD_DATA_LEN, &errContext);
    if (ret) {
        HAL_HandleError(ret, errContext);
    }

    printf("\n##### Setting up ZMOD4510 sensor #####\n");
    
    /* ZMOD4510 data structure initialization */
    dev4510.i2c_addr = ZMOD4510_I2C_ADDR;
    dev4510.pid = ZMOD4510_PID;
    dev4510.init_conf = &zmod_no2_o3_sensor_cfg[INIT];
    dev4510.meas_conf = &zmod_no2_o3_sensor_cfg[MEASUREMENT];
    dev4510.prod_data = prod_data4510;

    ret = detect_and_configure(&dev4510, ZMOD4510_PROD_DATA_LEN, &errContext);
    if (ret) {
        printf("Failed to find or initialize ZMOD4510 sensor. Running iaq_2nd_gen algorithm without compensation for oxidizing gases.\n");
    }
    else {
        compSensor = &dev4510;
    }

    printf("\n##### Setting up HSxxxx sensor #####\n");

    /* Try finding a Renesas temperature and humidity sensor - example will work 
     * without it, but results will be less accurate. */
    ret = HSxxxx_Init(&hsxxxx, &hal);
    if ( ret ) {
        printf("No temperature/humidity sensor found, using on-chip");
        printf(" temperature sensor and 50%% relative humidity!\n\n");
    }
    else {
        htSensor = &hsxxxx;
        printf("Found %s humdity & temperature sensor\n\n", HSxxxx_Name ( htSensor ));
    }
    /* Set default values for temperature and humidity: These values will be used
     * if no sensor is detected or if reading the sensor fails. 
     * The temperature value of -300°C causes the algo to use the on-chip temperature
     * measurement of the gas sensor. However, an external temperature and humidity
     * sensor provides better accuracy and is the preferred input source. */
    htResults.temperature = -300;
    htResults.humidity    =  50;

    /* One-time initialization of the algorithm. Handle passed to calculation
     * function. */
    ret = init_iaq_2nd_gen(&algo_handle);
    if (ret) {
        HAL_HandleError(ret, "Algorithm initialization");
    }

    while ( 1 ) {
        remainingLoopTime = 3000;  /* loop period is 3s */
        
        /* Trigger compensation measurement cycles every 6 seconds */
        if ( compSensor && (loop_cnt == 0) ) {
            ret = zmod4xxx_start_measurement(compSensor);
            if (ret) {
                HAL_HandleError ( ret, "starting ZMOD4510 measurement" );
            }
        }
        /* Trigger a IAQ measurement on the ZMOD4410 every 3 seconds */
        ret = zmod4xxx_start_measurement(&dev);
        if (ret) {
            HAL_HandleError ( ret, "starting ZMOD4410 measurement" );
        }
    
        if ( htSensor ) {
            HSxxxx_Measure(htSensor, &htResults);
            algo_input.humidity_pct     = htResults.humidity;
            algo_input.temperature_degc = htResults.temperature;
            remainingLoopTime -= HSxxxx_MeasurementDuration(htSensor);
        }
    
        dev.delay_ms (remainingLoopTime);
    
        read_and_verify(&dev, adc_result, "ZMOD4410");
        algo_input.adc_result = adc_result;
        if ( compSensor && (loop_cnt == 1) ) {
            read_and_verify(compSensor, adc_result4510, "ZMOD4510");
            algo_input.adc_rmox3_4510 = adc_result4510 + RMOX3_OFFSET;
        }
    
        /* Calculate algorithm results. */
        ret = calc_iaq_2nd_gen(&algo_handle, &dev, compSensor, &algo_input, &algo_results);
        
        printf("*********** Measurements ***********\n");
        for (int i = 0; i < 13; i++) {
            printf(" Rmox[%2d]         = %8.3f kOhm\n", i, algo_results.rmox[i] / 1e3);
        }
        if ( compSensor ) {
            printf(" ZMOD4510_Rmox[3] = %8.3f kOhm\n", algo_results.zmod4510_rmox3 / 1e3);
        }
        printf(" Rcda             = %8.3f kOhm\n", pow(10, algo_results.log_rcda) / 1e3);
        printf(" EtOH             = %8.3f ppm\n", algo_results.etoh);
        printf(" TVOC             = %8.3f mg/m3\n", algo_results.tvoc);
        printf(" eCO2             = %8.0f ppm\n", algo_results.eco2);
        printf(" IAQ              = %8.1f\n", algo_results.iaq);
        printf(" Rel IAQ          = %8.1f\n", algo_results.rel_iaq);
        if ( htSensor ) {
            printf(" Humidity         = %8.2f %%rH\n", htResults.humidity);
            printf(" Temperature      = %8.2f degC\n", htResults.temperature);
        }
    
        /* Check validity of the algorithm results. */
        switch (ret) {
        case IAQ_2ND_GEN_STABILIZATION:
            /* The sensor should run for at least 60 cycles to stabilize.
             * Algorithm results obtained during this period SHOULD NOT be
             * considered as valid outputs! */
            printf("Warm-Up!\n");
            break;
        case IAQ_2ND_GEN_OK:
            printf("Valid\n");
            break;
        /* Notification from Sensor self-check. For more information, read the
         * Datasheet, section "Conditioning, Sensor Self-Check Status, and 
         * Stability". */
        case IAQ_2ND_GEN_DAMAGE:
            printf("Warning: The sensor reported a potential damage error. At this time, output may be inaccurate.\n");
            printf("Please check again after 1 hour. If this error persists, it is recommended to check");
            printf("the sensor performance. See the ZMOD4410 datasheet for more details.\n");
            break;
        /* Exit program due to unexpected error. */
        default:
            HAL_HandleError(ret, "Algorithm calculation");
        }
    
        loop_cnt += 1;
        loop_cnt %= 2; // one complete measurement cycle is 2 loop counts
    }
    return 0;
}


/* This function is used to detect and configure a gas sensor.
 * In addition, the cleaning procedure is executed if required (this is 
 * just required once in sensor lifetime) */
int detect_and_configure(zmod4xxx_dev_t* sensor, int pd_len, char const** errContext) {
    uint8_t  track_number[ZMOD4XXX_LEN_TRACKING];

    ret = zmod4xxx_init(sensor, &hal);
    if (ret) {
        *errContext = "sensor initialization";
        return ret;
    }
    
    /* Read product ID and configuration parameters. */
    ret = zmod4xxx_read_sensor_info(sensor);
    if (ret) {
        *errContext = "reading sensor information";
        return ret;
    }
    
    /* Retrieve sensors unique tracking number and individual trimming information.
     * Provide this information when requesting support from Renesas.
     * Otherwise this function is not required for gas sensor operation. */
    ret = zmod4xxx_read_tracking_number(sensor, track_number);
    if (ret) {
        *errContext = "Reading tracking number";
        return ret;
    }
    printf("Sensor tracking number: x0000");
    for (int i = 0; i < sizeof(track_number); i++) {
        printf("%02X", track_number[i]);
    }
    printf("\n");
    printf("Sensor trimming data:");
    for (int i = 0; i < pd_len; i++) {
        printf(" %i", prod_data[i]);
    }
    printf("\n");

  
    /* Start the cleaning procedure. Check the Datasheet on indications
     * of usage. IMPORTANT NOTE: The cleaning procedure can be run only once
     * during the modules lifetime and takes 1 minute. */
    ret = zmod4xxx_cleaning_start(sensor);
    if (ret == ZMOD4XXX_OK) {
        printf("Sensor cleaning started. This takes approximately 1 min ...\n");
        sensor->delay_ms(60000);
        
        /* The ZMOD4xxx internal clock may have some deviation. Check the
         * cleaning status repeatedly and allow up to 30s longer runtime. */
        for (int i=0; i<300; ++i) {
            ret = zmod4xxx_cleaning_finalize(sensor);
            if (ret != ERROR_SENSOR_BUSY) {
                break;
            }
            sensor->delay_ms(100);
        }
    }
    
    /* Check for errors generated by zmod4xxx_cleaning start or 
     * zmod4xxx_cleaning_finalize. */
    if (ret == ERROR_CLEANING) {
        printf("Sensor cleaning skipped as cleaning has been performed already.\n");
    }
    else if (ret) {
        *errContext = "sensor cleaning";
        return ret;
    }

    /* Determine calibration parameters and configure measurement. */
    ret = zmod4xxx_prepare_sensor(sensor);
    if (ret) {
        *errContext = "sensor preparation";
        return ret;
    }
    return 0;
}

/* This function read the gas sensor results and checks for result validity. */
void read_and_verify(zmod4xxx_dev_t* sensor, uint8_t* result, char const* id) {
    /* Verify completion of measurement sequence. */
    ret = zmod4xxx_read_status(sensor, &zmod4xxx_status);
    if (ret) {
        HAL_HandleError(ret, "Reading sensor status");
    }
    /* Check if measurement is running. */
    if (zmod4xxx_status & STATUS_SEQUENCER_RUNNING_MASK) {
        /* Check if reset during measurement occured. For more information,
         * read the Programming Manual, section "Error Codes". */
        ret = zmod4xxx_check_error_event(sensor);
        switch (ret) {
        case ERROR_POR_EVENT:
            HAL_HandleError(ret, "Reading result: Unexpected sensor reset!");
            break;
        case ZMOD4XXX_OK:
            HAL_HandleError(ret, "Reading result: Wrong sensor setup!");
            break;
        default:
            HAL_HandleError(ret, "Reading result: Unknown error!");
            break;
        }
    }
    /* Read sensor ADC output. */
    ret = zmod4xxx_read_adc_result(sensor, result);
    if (ret) {
        HAL_HandleError(ret, "Reading ADC results");
    }
    
    /* Check validity of the ADC results.
     * - ERROR_POR_EVENT: An unexpected reset appeared
     * - ERROR_ACCESS_CONFLICT: ADC data was read while the sensor was running
     * For additional information refer to section "Error Codes" in 
     * Programming Manual. */
    ret = zmod4xxx_check_error_event(sensor);
    if (ret) {
        HAL_HandleError(ret, "Reading ADC result status");
    }
}

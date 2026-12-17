/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdbool.h>
#include <string.h>

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
typedef struct
{
  TIM_HandleTypeDef *timer;
  uint32_t input1;
  uint32_t input2;
} MotorChannel;

typedef struct
{
  const char *name;
  int8_t motorPercent[6];
  bool signedSpeed;
} ActionCommand;

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define MOTOR_COUNT          6U
#define MOTOR_MIN_DUTY_PERCENT 60U
#define COMMAND_TIMEOUT_MS   300U
#define SERIAL_QUEUE_SIZE    128U
#define COMMAND_BUFFER_SIZE  48U

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
TIM_HandleTypeDef htim2;
TIM_HandleTypeDef htim3;
TIM_HandleTypeDef htim4;

UART_HandleTypeDef huart1;

/* USER CODE BEGIN PV */
/* UART order: left track, right track, swing, boom, stick, bucket. */
static const MotorChannel motors[MOTOR_COUNT] =
{
  { &htim2, TIM_CHANNEL_1, TIM_CHANNEL_2 },
  { &htim2, TIM_CHANNEL_3, TIM_CHANNEL_4 },
  { &htim3, TIM_CHANNEL_1, TIM_CHANNEL_2 },
  { &htim3, TIM_CHANNEL_3, TIM_CHANNEL_4 },
  { &htim4, TIM_CHANNEL_1, TIM_CHANNEL_2 },
  { &htim4, TIM_CHANNEL_3, TIM_CHANNEL_4 }
};

/* Motor order matches M. Turning halves the inner track command. */
static const ActionCommand actions[] =
{
  { "FWD",     { 100, 100,   0,    0,    0,   0 }, false },
  { "BACK",    {-100,-100,   0,    0,    0,   0 }, false },
  { "LEFT",    {  50, 100,   0,    0,    0,   0 }, false },
  { "RIGHT",   { 100,  50,   0,    0,    0,   0 }, false },
  { "ARMUP",   {   0,   0,   0,  100,  100,   0 }, false },
  { "ARMDOWN", {   0,   0,   0, -100, -100,   0 }, false },
  { "SWING",   {   0,   0, 100,    0,    0,   0 }, true  },
  { "BOOM",    {   0,   0,   0,  100,    0,   0 }, true  },
  { "STICK",   {   0,   0,   0,    0,  100,   0 }, true  },
  { "BUCKET",  {   0,   0,   0,    0,    0, 100 }, true  }
};

/* USART1 IRQ produces bytes. The main loop consumes them. */
static volatile uint8_t serialQueue[SERIAL_QUEUE_SIZE];
static volatile uint8_t serialHead;
static volatile uint8_t serialTail;
static volatile bool serialFault;
static uint8_t serialByte;

static char commandBuffer[COMMAND_BUFFER_SIZE];
static uint8_t commandLength;
static bool discardLine;
static bool commandActive;
static uint32_t lastCommandTick;

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_TIM2_Init(void);
static void MX_TIM3_Init(void);
static void MX_TIM4_Init(void);
static void MX_USART1_UART_Init(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
static void Motor_Write(const MotorChannel *motor, int16_t percent)
{
  uint32_t period = __HAL_TIM_GET_AUTORELOAD(motor->timer) + 1U;
  uint32_t magnitude = (uint32_t)((percent < 0) ? -percent : percent);
  uint32_t pulse = 0U;

  /* Keep zero stopped. Map nonzero commands onto 60..100 percent duty. */
  if (magnitude > 0U)
  {
    uint32_t minimumPulse = (period * MOTOR_MIN_DUTY_PERCENT) / 100U;
    pulse = minimumPulse + ((period - minimumPulse) * magnitude) / 100U;
  }

  /* Clear the opposite input first, including during direction changes. */
  if (percent < 0)
  {
    __HAL_TIM_SET_COMPARE(motor->timer, motor->input1, 0U);
    __HAL_TIM_SET_COMPARE(motor->timer, motor->input2, pulse);
  }
  else
  {
    __HAL_TIM_SET_COMPARE(motor->timer, motor->input2, 0U);
    __HAL_TIM_SET_COMPARE(motor->timer, motor->input1, pulse);
  }
}

static void Motor_StopAll(void)
{
  for (uint32_t i = 0U; i < MOTOR_COUNT; ++i)
  {
    Motor_Write(&motors[i], 0);
  }
  commandActive = false;
}

static void Motor_StartPwm(void)
{
  Motor_StopAll();
  for (uint32_t i = 0U; i < MOTOR_COUNT; ++i)
  {
    const MotorChannel *motor = &motors[i];
    if (HAL_TIM_PWM_Start(motor->timer, motor->input1) != HAL_OK ||
        HAL_TIM_PWM_Start(motor->timer, motor->input2) != HAL_OK)
    {
      Error_Handler();
    }
  }
}

static bool IsSpace(char value)
{
  return value == ' ' || value == '\t';
}

/* Parse exactly count signed percentages, including the leading separator. */
static bool ParseArguments(const char *line, int16_t *values, uint32_t count)
{
  for (uint32_t i = 0U; i < count; ++i)
  {
    if (!IsSpace(*line))
    {
      return false;
    }
    do
    {
      ++line;
    } while (IsSpace(*line));

    int16_t sign = (*line == '-') ? -1 : 1;
    if (*line == '-' || *line == '+')
    {
      ++line;
    }
    if (*line < '0' || *line > '9')
    {
      return false;
    }
    uint32_t magnitude = 0U;
    do
    {
      magnitude = magnitude * 10U + (uint32_t)(*line++ - '0');
      if (magnitude > 100U)
      {
        return false;
      }
    } while (*line >= '0' && *line <= '9');
    values[i] = (int16_t)magnitude * sign;
  }
  while (IsSpace(*line))
  {
    ++line;
  }
  return *line == '\0';
}

static bool ParseMotorCommand(const char *line, int16_t speeds[MOTOR_COUNT])
{
  return *line == 'M' && ParseArguments(line + 1, speeds, MOTOR_COUNT);
}

static bool ParseActionCommand(const char *line, int16_t speeds[MOTOR_COUNT])
{
  for (uint32_t i = 0U; i < sizeof(actions) / sizeof(actions[0]); ++i)
  {
    const ActionCommand *action = &actions[i];
    size_t length = strlen(action->name);
    if (strncmp(line, action->name, length) == 0 && IsSpace(line[length]))
    {
      int16_t speed;
      if (!ParseArguments(line + length, &speed, 1U) ||
          (!action->signedSpeed && speed < 0))
      {
        return false;
      }
      /* Every command replaces all six targets, stopping unused motors. */
      for (uint32_t motor = 0U; motor < MOTOR_COUNT; ++motor)
      {
        speeds[motor] = (int16_t)(speed * action->motorPercent[motor] / 100);
      }
      return true;
    }
  }
  return false;
}

static void Serial_Reply(const char *reply)
{
  (void)HAL_UART_Transmit(&huart1, (const uint8_t *)reply,
                         (uint16_t)strlen(reply), 5U);
}

static void Command_Process(const char *line)
{
  int16_t speeds[MOTOR_COUNT];
  if (strcmp(line, "STOP") == 0)
  {
    Motor_StopAll();
    Serial_Reply("OK\r\n");
  }
  else if (ParseMotorCommand(line, speeds) || ParseActionCommand(line, speeds))
  {
    __disable_irq();
    bool accepted = !serialFault;
    if (accepted)
    {
      for (uint32_t i = 0U; i < MOTOR_COUNT; ++i)
      {
        /* Reverse the two track commands for the installed motor wiring. */
        if (i < 2U)
        {
          speeds[i] = -speeds[i];
        }
        Motor_Write(&motors[i], speeds[i]);
      }
      lastCommandTick = HAL_GetTick();
      commandActive = true;
    }
    __enable_irq();
    if (accepted)
    {
      Serial_Reply("OK\r\n");
    }
  }
  else
  {
    Motor_StopAll();
    Serial_Reply("ERR\r\n");
  }
}

static void Serial_Consume(uint8_t value)
{
  if (value == '\r' || value == '\n')
  {
    if (discardLine)
    {
      discardLine = false;
    }
    else if (commandLength > 0U)
    {
      commandBuffer[commandLength] = '\0';
      Command_Process(commandBuffer);
    }
    commandLength = 0U;
  }
  else if (!discardLine)
  {
    if (commandLength >= sizeof(commandBuffer) - 1U ||
        ((value < ' ' || value > '~') && value != '\t'))
    {
      Motor_StopAll();
      discardLine = true;
      Serial_Reply("ERR\r\n");
    }
    else
    {
      commandBuffer[commandLength++] = (char)value;
    }
  }
}

static void Serial_ArmReceive(void)
{
  if (HAL_UART_Receive_IT(&huart1, &serialByte, 1U) != HAL_OK)
  {
    serialFault = true;
  }
}

static void Serial_Recover(void)
{
  Motor_StopAll();
  /* Drop any partial frame. Re-synchronize at its next line ending. */
  __disable_irq();
  (void)HAL_UART_AbortReceive(&huart1);
  __HAL_UART_CLEAR_OREFLAG(&huart1);
  serialHead = 0U;
  serialTail = 0U;
  commandLength = 0U;
  discardLine = true;
  serialFault = false;
  Serial_ArmReceive();
  __enable_irq();
  Serial_Reply("ERR RX\r\n");
}

static void Digger_Service(void)
{
  if (serialFault)
  {
    Serial_Recover();
    return;
  }
  if (commandActive && HAL_GetTick() - lastCommandTick >= COMMAND_TIMEOUT_MS)
  {
    Motor_StopAll();
    if (commandLength != 0U)
    {
      commandLength = 0U;
      discardLine = true;
    }
  }
  if (serialTail != serialHead)
  {
    uint8_t value = serialQueue[serialTail];
    serialTail = (uint8_t)((serialTail + 1U) % SERIAL_QUEUE_SIZE);
    Serial_Consume(value);
  }
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{
  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_TIM2_Init();
  MX_TIM3_Init();
  MX_TIM4_Init();
  MX_USART1_UART_Init();
  /* USER CODE BEGIN 2 */
  Motor_StartPwm();
  Serial_ArmReceive();
  Serial_Reply("READY\r\n");

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
    Digger_Service();
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.HSEPredivValue = RCC_HSE_PREDIV_DIV1;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLMUL = RCC_PLL_MUL9;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief TIM2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM2_Init(void)
{

  /* USER CODE BEGIN TIM2_Init 0 */

  /* USER CODE END TIM2_Init 0 */

  TIM_ClockConfigTypeDef sClockSourceConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};
  TIM_OC_InitTypeDef sConfigOC = {0};

  /* USER CODE BEGIN TIM2_Init 1 */

  /* USER CODE END TIM2_Init 1 */
  htim2.Instance = TIM2;
  htim2.Init.Prescaler = 0;
  htim2.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim2.Init.Period = 3599;
  htim2.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim2) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim2, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_Init(&htim2) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim2, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 0;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  if (HAL_TIM_PWM_ConfigChannel(&htim2, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_ConfigChannel(&htim2, &sConfigOC, TIM_CHANNEL_2) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_ConfigChannel(&htim2, &sConfigOC, TIM_CHANNEL_3) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_ConfigChannel(&htim2, &sConfigOC, TIM_CHANNEL_4) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM2_Init 2 */

  /* USER CODE END TIM2_Init 2 */
  HAL_TIM_MspPostInit(&htim2);

}

/**
  * @brief TIM3 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM3_Init(void)
{

  /* USER CODE BEGIN TIM3_Init 0 */

  /* USER CODE END TIM3_Init 0 */

  TIM_ClockConfigTypeDef sClockSourceConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};
  TIM_OC_InitTypeDef sConfigOC = {0};

  /* USER CODE BEGIN TIM3_Init 1 */

  /* USER CODE END TIM3_Init 1 */
  htim3.Instance = TIM3;
  htim3.Init.Prescaler = 0;
  htim3.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim3.Init.Period = 3599;
  htim3.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim3.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim3) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim3, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_Init(&htim3) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim3, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 0;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  if (HAL_TIM_PWM_ConfigChannel(&htim3, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_ConfigChannel(&htim3, &sConfigOC, TIM_CHANNEL_2) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_ConfigChannel(&htim3, &sConfigOC, TIM_CHANNEL_3) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_ConfigChannel(&htim3, &sConfigOC, TIM_CHANNEL_4) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM3_Init 2 */

  /* USER CODE END TIM3_Init 2 */
  HAL_TIM_MspPostInit(&htim3);

}

/**
  * @brief TIM4 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM4_Init(void)
{

  /* USER CODE BEGIN TIM4_Init 0 */

  /* USER CODE END TIM4_Init 0 */

  TIM_ClockConfigTypeDef sClockSourceConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};
  TIM_OC_InitTypeDef sConfigOC = {0};

  /* USER CODE BEGIN TIM4_Init 1 */

  /* USER CODE END TIM4_Init 1 */
  htim4.Instance = TIM4;
  htim4.Init.Prescaler = 0;
  htim4.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim4.Init.Period = 3599;
  htim4.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim4.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim4) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim4, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_Init(&htim4) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim4, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 0;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  if (HAL_TIM_PWM_ConfigChannel(&htim4, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_ConfigChannel(&htim4, &sConfigOC, TIM_CHANNEL_2) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_ConfigChannel(&htim4, &sConfigOC, TIM_CHANNEL_3) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_ConfigChannel(&htim4, &sConfigOC, TIM_CHANNEL_4) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM4_Init 2 */

  /* USER CODE END TIM4_Init 2 */
  HAL_TIM_MspPostInit(&htim4);

}

/**
  * @brief USART1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_USART1_UART_Init(void)
{

  /* USER CODE BEGIN USART1_Init 0 */

  /* USER CODE END USART1_Init 0 */

  /* USER CODE BEGIN USART1_Init 1 */

  /* USER CODE END USART1_Init 1 */
  huart1.Instance = USART1;
  huart1.Init.BaudRate = 115200;
  huart1.Init.WordLength = UART_WORDLENGTH_8B;
  huart1.Init.StopBits = UART_STOPBITS_1;
  huart1.Init.Parity = UART_PARITY_NONE;
  huart1.Init.Mode = UART_MODE_TX_RX;
  huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart1.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN USART1_Init 2 */

  /* USER CODE END USART1_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
/* USER CODE BEGIN MX_GPIO_Init_1 */
/* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

/* USER CODE BEGIN MX_GPIO_Init_2 */
/* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
  if (huart != &huart1 || serialFault)
  {
    return;
  }
  if (huart->ErrorCode != HAL_UART_ERROR_NONE)
  {
    serialFault = true;
    return;
  }

  uint8_t next = (uint8_t)((serialHead + 1U) % SERIAL_QUEUE_SIZE);
  if (next == serialTail)
  {
    serialFault = true;
    return;
  }
  serialQueue[serialHead] = serialByte;
  serialHead = next;
  Serial_ArmReceive();
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
  if (huart == &huart1)
  {
    serialFault = true;
  }
}

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  /* Initialization can fail before all timer handles are available. */
  for (uint32_t i = 0U; i < MOTOR_COUNT; ++i)
  {
    if (motors[i].timer->Instance != NULL)
    {
      Motor_Write(&motors[i], 0);
    }
  }
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}

#ifdef  USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */

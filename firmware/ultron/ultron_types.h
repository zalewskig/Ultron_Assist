#pragma once

enum UltronState {
  ST_IDLE = 0,
  ST_LISTENING,
  ST_THINKING,
  ST_SPEAKING,
  ST_ECHO,
  ST_SYS_INFO,
  ST_ERROR
};

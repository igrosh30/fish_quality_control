#pragma once 

#include <iostream>
#include <sys/wait.h>
//#include <gpiod.h>
#include <ctime>
#include <unistd.h>

#include "TankProtocol.hpp"
#include "FSM.hpp"

using namespace std;



enum class tank_manager_state
{
    IDLE,
    CHECK_TANK,
    WAIT_CYCLE_START,
    WAIT_CYCLE_DONE,
    CAPTURE,//were we call fork()
    PUSH_DATA
};

enum class link_setp
{
    IDLE,
    WAITING,
};

class StatusRegistry; // only referenced here; full definition in StatusRegistry.hpp
class EventLog;       // only referenced here; full definition in EventLog.hpp

inline const char* to_string(tank_manager_state s)
{
    switch (s)
    {
        case tank_manager_state::IDLE:            return "IDLE";
        case tank_manager_state::CHECK_TANK:      return "CHECK_TANK";
        case tank_manager_state::WAIT_CYCLE_START: return "WAIT_CYCLE_START";
        case tank_manager_state::WAIT_CYCLE_DONE: return "WAIT_CYCLE_DONE";
        case tank_manager_state::CAPTURE:         return "CAPTURE";
        case tank_manager_state::PUSH_DATA:       return "PUSH_DATA";
        default:                                  return "UNKNOWN";
    }
}

inline const char* to_string(link_setp s)
{
    switch (s)
    {
        case link_setp::IDLE:    return "IDLE";
        case link_setp::WAITING: return "WAITING";
        default:                 return "UNKNOWN";
    }
}


class WaterTank_Manager
{
    private:
        LinuxSerialTransport serial;
        TankProtocol tankLink;//this receives a ready transp.link - LinuxSerialTransport 
        
        
        clk::time_point setup_entry;
        uint8_t ping_tries = 0;
        uint8_t ask_tries = 0;

        
        bool waiting_response = false;

        EventLog* elog = nullptr; // not set -> child exits are simply not logged

    public:
        FSM<tank_manager_state> managerFSM;
        FSM<link_setp> linkFSM;

        const uint8_t SENSOR_CAP_TIMEOUT = 31; //minutes - change for testing
        const uint32_t DRAIN_TIMEOUT = 3;//minutes
        const uint32_t FILL_TIMEOUT = 2;//minutes

        //-----LINK TIMEOUTS--------
        const uint32_t POLL_PERIOD  = 2;   // seconds between polls
        const uint32_t REPLY_WINDOW = 2;   // seconds to wait for an answer
        const uint32_t LINK_DEAD    = 10;  // seconds of silence = dead
        clk::time_point last_reply;
    
        pid_t sens_pid = -1; // initialized: register_status() reads it before the first fork
        pid_t pid_push = -1;
        tank_state current_tank_state = tank_state::CHECK_STABILITY;
        tank_state temp_tank_state = tank_state::CHECK_STABILITY;
        void setup(const char* port,speed_t baud);
        void set_event_log(EventLog* log) { elog = log; }
        void register_status(StatusRegistry& r);//call once from main, after setup()
        void update_state();
        void update_link();//running com periodically
        bool const isLinkActive();

        pid_t sensor_fork();
        pid_t push_fork(int to_send);
};


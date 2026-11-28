#include "WaterTank_Manager.hpp"
#include "StatusRegistry.hpp"
#include "EventLog.hpp"


//TODO's
/*
    1- add timeouts so even if the sensors are not working, we can still perform this! ✅
    2- add the restart / reboot safety state  
    3- add a test function for the GPIOS before run the tank state update
    4- add a fuction that looks to diagnose the GPIOS everytime! maybe it can start working?... or still if we have this it can send us the error! 
    5- Check if we need to be calling always pumpOn for pumping the water- I thikn not bc this is a relay - check 

   🚨 /dev/ttyACM0 - ACM stands for the ACM modem on the USB bus. Arduino UNOs (and similar) will appear using this name.

*/

void WaterTank_Manager::setup(const char* port,speed_t baud)
{

    if(serial.init(port,baud))// se vai a baixo fudeu
    {
        std::cout<<"error initializing COM with tank_sensors!";
        return;
    }
    tankLink.init(&serial, NodeId::HOST);
    
    managerFSM.init(tank_manager_state::IDLE, "tank", to_string);
    linkFSM.init(link_setp::IDLE, "link", to_string);

}

void WaterTank_Manager::update_link()
{
    switch(linkFSM.state())
    {
        case link_setp::IDLE:
            if(linkFSM.time_in_state() >= std::chrono::seconds(POLL_PERIOD))
            {
                //ask
                this->tankLink.askTankState();
                linkFSM.set_state(link_setp::WAITING, "poll period elapsed, state requested");
            }
            break;
        
        case link_setp::WAITING:
            const auto last_state = this->current_tank_state;
            if(tankLink.poll_tank_state(this->current_tank_state))
            {
                if(elog && last_state != this->current_tank_state)
                {
                    elog->transition("box", to_string(last_state), to_string(current_tank_state), "reported by Arduino");
                }
                last_reply = clk::now();//received reply
                linkFSM.set_state(link_setp::IDLE, "reply received");
            }
            else if(linkFSM.time_in_state() >= std::chrono::seconds(REPLY_WINDOW))
            {
                //Timeout... try again
                linkFSM.set_state(link_setp::IDLE, "reply window timed out");
            }
            break;
    }
}
bool const WaterTank_Manager::isLinkActive() 
{
    return (clk::now()- last_reply ) <= std::chrono::seconds(LINK_DEAD);

}

void WaterTank_Manager::update_state()//needs access to sensors! 
{       
    int st;
    int ret;
    switch(managerFSM.state())
    {
        case tank_manager_state::IDLE:
            
            if(managerFSM.time_in_state() >= std::chrono::minutes(SENSOR_CAP_TIMEOUT))
            {
                std::cout << "[TIMEOUT] -> CHECK_TANK" << std::endl;
                managerFSM.set_state(tank_manager_state::CHECK_TANK, "sensor cycle timeout 30min");
            }
            break;

        case tank_manager_state::CHECK_TANK:
            if(current_tank_state == tank_state::READY)
            {
                tankLink.sendStartCycle(); 
                std::cout << "[CHECK_TANK] -> sendStartCycle going to WAIT..." << std::endl;
                managerFSM.set_state(tank_manager_state::WAIT_CYCLE_START, "tank READY, start cycle sent");
                return;
            }
            if(managerFSM.time_in_state()>= std::chrono::minutes(FILL_TIMEOUT+DRAIN_TIMEOUT))
            {
                std::cout << "[CHECK_TANK] -> tank wasn't ready... couldn't send start cycle" << std::endl;
                std::cout << "[CHECK_TANK] -> [IDLE]" << std::endl;
                managerFSM.set_state(tank_manager_state::IDLE, "tank not READY within drain+fill window");
            }
            break;
        
        case tank_manager_state::WAIT_CYCLE_START: //⚠️NEED to check this... 
            if(current_tank_state != tank_state::READY)
            {
                //means received the startCycle!
                managerFSM.set_state(tank_manager_state::WAIT_CYCLE_DONE, "tank left READY, cycle started");
            }
            else if (managerFSM.time_in_state() >= std::chrono::seconds(POLL_PERIOD))//to resend the sendStart
            {
                std::cout << "[MGR] !! START_CYCLE lost, retrying" << std::endl;
                managerFSM.set_state(tank_manager_state::CHECK_TANK, "start cycle lost, retrying");
            }
            break;
        case tank_manager_state::WAIT_CYCLE_DONE:
            
            if(current_tank_state == tank_state::READY)
            {
                std::cout << "[RECEIVED TANK READY STATE] -> let's capture" << std::endl;
                sens_pid = this->sensor_fork();
                managerFSM.set_state(tank_manager_state::CAPTURE, "tank READY, sensor script forked");
                return;
            }
            if(managerFSM.time_in_state() >= std::chrono::minutes(FILL_TIMEOUT+DRAIN_TIMEOUT+2))    
            {
                //error! something with the tank...
            }
            break;
            
        case tank_manager_state::CAPTURE:
            ret = waitpid(sens_pid,&st,WNOHANG);
            if(ret == 0) return;
            if (ret == -1) return;
            if(elog)
            {
                // the python script has no result enum: report its raw exit code
                const char* status;
                int code;
                if (WIFEXITED(st))
                {
                    code = WEXITSTATUS(st);
                    status = (code == 0) ? "SUCCESS" : (code == 127 ? "EXEC_FAILED" : "ERROR");
                }
                else { code = 200; status = "KILLED"; }
                elog->child_exit("tank", sens_pid, status, code);
            }
            this->pid_push = push_fork(1);//always send 1
            if(this->pid_push > 0)
                managerFSM.set_state(tank_manager_state::PUSH_DATA, "Sending Data");
            else
                managerFSM.set_state(tank_manager_state::IDLE, "push fork failed");


            break;
        case tank_manager_state::PUSH_DATA:
            ret = waitpid(this->pid_push,&st,WNOHANG);//NEED to add a TIMEOUT on waiting the
            if(ret == 0) return;//still runing
            if(ret == -1) return;//error - we are not treating this...
            managerFSM.set_state(tank_manager_state::IDLE,"push_captures exit ok ");
            
    }
}


void WaterTank_Manager::register_status(StatusRegistry& r)
{
    using std::chrono::duration_cast;
    using std::chrono::seconds;

    r.add("tank.state", [this] { return to_string(managerFSM.state()); });

    r.add("tank.time_in_state_s", [this] {
        return duration_cast<seconds>(managerFSM.time_in_state()).count();
    });

    r.add("tank.next_cycle_in_s", [this]() -> nlohmann::json {
        if (managerFSM.state() != tank_manager_state::IDLE)
            return nullptr;   // countdown only means something in IDLE
        auto left = std::chrono::minutes(SENSOR_CAP_TIMEOUT) - managerFSM.time_in_state();
        auto s = duration_cast<seconds>(left).count();
        return s > 0 ? s : 0;
    });

    r.add("tank.link_state",  [this] { return to_string(linkFSM.state()); });
    r.add("tank.link_active", [this] { return isLinkActive(); });

    r.add("tank.last_reply_age_s", [this]() -> nlohmann::json {
        if (last_reply == clk::time_point{})
            return nullptr;   // still at its default value: never got a reply
        return duration_cast<seconds>(clk::now() - last_reply).count();
    });

    r.add("tank.tank_state", [this] { return to_string(current_tank_state); });
    r.add("tank.sens_pid",   [this] { return sens_pid; });
}

pid_t WaterTank_Manager::sensor_fork()
{
    pid_t p_id = fork();

    if(p_id)
        return p_id;
    
    char* argv_sen[] =
    {
        (char*)"/home/ciimar/fish_quality_control/env/bin/python3",   
        (char*)"/home/ciimar/fish_quality_control/sensor_capture/src/I4FSensReadRawData.py",
        (char*)"-c",
        (char*)"/home/ciimar/fish_quality_control/sensor_capture/config/sensors_config.json",
        (char*)"-o",
        (char*)"/home/ciimar/fish_quality_control/data/pending",
        nullptr
    };
    execv("/home/ciimar/fish_quality_control/env/bin/python3", argv_sen);
    // only reached if execv FAILED:
    perror("execv sensor");
    _exit(127);
}


pid_t WaterTank_Manager::push_fork(int to_send)
{
    pid_t p_id = fork();
    if(p_id != 0)
        return p_id;

    std::string n = std::to_string(to_send);
    char* argv_push[] = { //THE PATH IS HARDCODED TO NAME MAHCINE!
        (char*)"push_captures",//binary to run
        (char*)n.c_str(),
        /*only if we want to pass the path 
        (char*) "/home/ciimar/fish_quality_control/data/fotos_teste_v2",
        */
        nullptr
    };
    execv("/home/ciimar/fish_quality_control/push_captures/push_captures", argv_push);
    perror("execv push");
    _exit(127);
}


// bool is_nightTime() const
// {
//     time_t now = time(nullptr);
//     struct tm datetime = *localtime(&now);
//     return datetime.tm_hour >= 18 || datetime.tm_hour <= 7; //21h to 7h: Night Time
// }
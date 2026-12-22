#include "StereoCapture.hpp"

namespace fs = std::filesystem;

bool StereoCapture::init_camera()
{
    //connect the object to the hardware
    
    /*before connecting the zed object we can define the parameters:
     // Set configuration parameters
        InitParameters init_params;
        init_params.camera_resolution = RESOLUTION::HD720;         // Use HD720 video mode for USB cameras
        init_params.camera_resolution = RESOLUTION::HD1200;        // Use HD1200 video mode for GMSL cameras
        init_params.camera_fps = 60;                               // Set fps at 60
        Resolucao: 2208 x 1242 
    */
    
    sl::InitParameters init_params;
    init_params.camera_resolution = sl::RESOLUTION::HD2K;
    if(zed.open(init_params) != sl::ERROR_CODE::SUCCESS)
    {
        std::cout << "Error opening camerra...exit program " << std::endl;
        camera_on = false;
    }
    else
    {   
        // zed.setCameraSettings(VIDEO_SETTINGS::AEC_AGC, 0);   // kill auto
        // zed.setCameraSettings(VIDEO_SETTINGS::EXPOSURE, 2);  // ~0.8 ms
        // zed.setCameraSettings(VIDEO_SETTINGS::GAIN, 0);      // no amplification
        // zed.setCameraSettings(VIDEO_SETTINGS::WHITEBALANCE_TEMPERATURE, 5500);
        camera_on = this->calibrate(150);
    }
    return camera_on;
}

bool StereoCapture::calibrate(int num_frames)//@15fps - num_frames * fps = time s
{
    int num_errors = 0;
    for(int i= 0; i< num_frames; i++)
    {
        auto grab_status = zed.grab();
        int exposure = 0;
        int gain = 0;
        int white_balance = 0;

        zed.getCameraSettings(sl::VIDEO_SETTINGS::EXPOSURE, exposure);
        zed.getCameraSettings(sl::VIDEO_SETTINGS::GAIN, gain );
        zed.getCameraSettings(sl::VIDEO_SETTINGS::WHITEBALANCE_TEMPERATURE, white_balance);
        if(grab_status != sl::ERROR_CODE::SUCCESS)
        {
            std::cerr << "zed.grab() failed on the try: "<<i<< sl::toString(grab_status)<< std::endl;
            num_errors++;
        }
        else 
        {
            std::cout << "Frame " << i << "," << exposure << "," << gain << "," << white_balance << std::endl;            //DISCARD IMAGES from SDK/CAM
            zed.retrieveImage(image_left,sl::VIEW::LEFT);
            zed.retrieveImage(image_right,sl::VIEW::RIGHT);
        }
    }
    if(num_errors > int(num_frames/2))
    {
        std::cout<< "too many errors! "<<num_errors<< std::endl;
        return false;
    }
    return true;
}

int StereoCapture::capture_images(int num, const std::string& folder_path)
{
    int saved = 0;
    if(!camera_on || num <= 0)  return -1;    
    //verify if folder_path exists -> if not create!
    if(!fs::is_directory(folder_path))
    {
        std::cout<<"File path doesn't exist...\nCreating the new folder";//need to create only will be created once! 
        fs::create_directories(folder_path);
        //return 0; do I return?!
    }
    
    //let's grab a image! - PROBLEM: if we want 2 photos but the loop runs fast that in less than a second it takes the photo- 1st will be overwritten
    for(int i = 0; i<num; i++)
    {
        if(zed.grab() == sl::ERROR_CODE::SUCCESS)
        {
            //zed.retrieveImage(image_right,VIEW::RIGHT);
            zed.retrieveImage(image_left,sl::VIEW::LEFT);
            zed.retrieveImage(image_right,sl::VIEW::RIGHT);

            // build YYYYMMDD-HHMMSS timestamp
            std::time_t t = std::time(nullptr);
            std::ostringstream oss;
            oss << std::put_time(std::localtime(&t), "%Y%m%d-%H%M%S");
            std::string stamp = oss.str();                 

            //auto timestamp_l = zed.getTimestamp(sl::TIME_REFERENCE::IMAGE); std::to_string(timestamp_l.getMilliseconds());
            //auto timestamp_r = zed.getTimestamp(sl::TIME_REFERENCE::IMAGE);

            std::string path_l = folder_path + "/" + stamp + "_left.png";            
            std::string path_r = folder_path + "/" + stamp + "_right.png";
            
            //std::cout<<"Stored path: "<<path<<std::endl;
            if(image_left.write(sl::String(path_l.c_str())) == sl::ERROR_CODE::SUCCESS && image_right.write(sl::String(path_r.c_str())) == sl::ERROR_CODE::SUCCESS)
            {
                saved++;
                std::cout<<"images stored at:"<<std::endl;
                std::cout<<"LEFT:"<<path_l<<std::endl;
                std::cout<<"RIGHT:"<<path_r<<std::endl;
            }
        }
    }

    return saved;
}

bool StereoCapture::close_camera()
{
    zed.close();
    return true;
}

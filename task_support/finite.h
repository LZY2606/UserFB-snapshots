#pragma once
#include <cmath>
#include <stdexcept>
#include <string>
inline void task_finite(double x,const char* field){if(!std::isfinite(x))throw std::runtime_error(std::string("NONFINITE ")+field);}
inline void task_close(double x,double y,double tol,const char* field){task_finite(x,field);task_finite(y,"expected");if(std::abs(x-y)>tol)throw std::runtime_error(std::string("MISMATCH ")+field);}

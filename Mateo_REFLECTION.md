# Mateo Estrada reflection

the agent was most reliable for implementing an onboarding me on libraries that was used for different
sensors. With working with the pi being new to me, a lot of libraries or APIs exist that I wasn't initially 
sure on how to use, as well as some of the resources online being obscure because most libraries are
geared towards python, and their C counterparts are not as widely used. Rpicam was one of the libraries 
that was important to understand before implementing and make sure that everything was set up for 
future dependencies on other sensors. It was least reliable when troubleshooting issues with the actual
hardware. Again, thinks like connecting all the sensors to their respective pins and making sure that the
pi's configs were correctly set to work properly with the sensors was something new to me, so I 
sometimes tried to ask claude to help assist in the setup, but it required a lot of context in terms of 
what hardware was available to me and a lot of back and forth prompting, that I felt that just googling 
in this case was more helpful. One bug it introduced, relating to the hardware, was that my PIR sensor
was, as I found out, too close to the wifi connection that the pi was receiving, interfering with
the sensor readings of the PIR, as well as a faulty vcc wire. Claude saw these erroneous reads in the 
tests I was running and overcompensated by running a series of tests that weren't aware of the actual hardware issue,
when the issue itself was not a software issue, which was only solved by me looking up common problems
with the PIR sensor we bought.
